#pragma once

// In-process fake D-Bus services (systemd, object mapper, inventory manager,
// state services and IPMI logging). A single sd-bus connection owns every
// well-known name and answers each method call from a worker thread.

#include <sys/socket.h>
#include <sys/un.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-id128.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct FakeBusCall
{
    std::string path;
    std::string interface;
    std::string member;
    std::string firstString;
    int present = -1;
};

class FakeBus
{
  public:
    static constexpr auto inventoryService =
        "xyz.openbmc_project.Test.Inventory";

    std::atomic<bool> mapperFails{false};
    std::atomic<bool> notifyFails{false};
    std::atomic<bool> selFails{false};

    FakeBus() = default;
    FakeBus(const FakeBus&) = delete;
    FakeBus& operator=(const FakeBus&) = delete;

    ~FakeBus()
    {
        stop();
    }

    bool start()
    {
        if (sd_bus_open(&bus) < 0)
        {
            bus = nullptr;
            return startPrivate();
        }
        for (const char* name :
             {"org.freedesktop.systemd1", "xyz.openbmc_project.ObjectMapper",
              inventoryService, "xyz.openbmc_project.State.Chassis",
              "xyz.openbmc_project.State.Host0",
              "xyz.openbmc_project.Logging.IPMI"})
        {
            if (sd_bus_request_name(bus, name, 0) < 0)
            {
                stop();
                return startPrivate();
            }
        }
        if (sd_bus_add_filter(bus, nullptr, &FakeBus::filter, this) < 0)
        {
            stop();
            return startPrivate();
        }
        running = true;
        worker = std::thread([this] {
            while (running)
            {
                if (sd_bus_process(bus, nullptr) > 0)
                {
                    continue;
                }
                sd_bus_wait(bus, 20000);
            }
        });
        return true;
    }

    void stop()
    {
        running = false;
        if (worker.joinable())
        {
            worker.join();
        }
        for (auto* c : conns)
        {
            sd_bus_flush_close_unref(c);
        }
        conns.clear();
        if (listenFd >= 0)
        {
            ::close(listenFd);
            listenFd = -1;
            ::unlink(sockPath.c_str());
            ::rmdir(sockDir.c_str());
            unsetenv("DBUS_STARTER_BUS_TYPE");
            unsetenv("DBUS_SYSTEM_BUS_ADDRESS");
        }
        if (bus != nullptr)
        {
            sd_bus_flush_close_unref(bus);
            bus = nullptr;
        }
    }

    std::vector<FakeBusCall> callsFor(const std::string& member)
    {
        std::lock_guard<std::mutex> lock(mutex);
        std::vector<FakeBusCall> out;
        for (const auto& c : calls)
        {
            if (c.member == member)
            {
                out.push_back(c);
            }
        }
        return out;
    }

    bool waitForCalls(
        const std::string& member, size_t count,
        std::chrono::milliseconds timeout = std::chrono::milliseconds(5000))
    {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, timeout, [&] {
            size_t n = 0;
            for (const auto& c : calls)
            {
                n += (c.member == member) ? 1 : 0;
            }
            return n >= count;
        });
    }

  private:
    // Used when no D-Bus daemon is reachable: sdbusplus::bus::new_default()
    // is pointed at a unix socket served by this process in peer-to-peer
    // mode, answering Hello itself.
    bool startPrivate()
    {
        char tmpl[] = "/tmp/fakebus_XXXXXX";
        if (mkdtemp(tmpl) == nullptr)
        {
            return false;
        }
        sockDir = tmpl;
        sockPath = sockDir + "/bus";
        listenFd =
            ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        std::strncpy(addr.sun_path, sockPath.c_str(),
                     sizeof(addr.sun_path) - 1);
        if (listenFd < 0 ||
            ::bind(listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) <
                0 ||
            ::listen(listenFd, 16) < 0)
        {
            stop();
            return false;
        }
        setenv("DBUS_STARTER_BUS_TYPE", "system", 1);
        setenv("DBUS_SYSTEM_BUS_ADDRESS", ("unix:path=" + sockPath).c_str(), 1);
        running = true;
        worker = std::thread([this] {
            while (running)
            {
                int fd = ::accept4(listenFd, nullptr, nullptr, SOCK_CLOEXEC);
                if (fd >= 0)
                {
                    sd_bus* b = nullptr;
                    sd_id128_t id;
                    sd_id128_randomize(&id);
                    if (sd_bus_new(&b) >= 0 && sd_bus_set_fd(b, fd, fd) >= 0 &&
                        sd_bus_set_server(b, 1, id) >= 0 &&
                        sd_bus_add_filter(b, nullptr, &FakeBus::filter, this) >=
                            0 &&
                        sd_bus_start(b) >= 0)
                    {
                        conns.push_back(b);
                    }
                    else if (b != nullptr)
                    {
                        sd_bus_unref(b);
                    }
                }
                for (size_t i = 0; i < conns.size();)
                {
                    int r = 0;
                    while ((r = sd_bus_process(conns[i], nullptr)) > 0)
                    {}
                    if (r < 0)
                    {
                        sd_bus_flush_close_unref(conns[i]);
                        conns.erase(conns.begin() + i);
                        continue;
                    }
                    ++i;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        });
        return true;
    }

    int listenFd = -1;
    std::string sockDir;
    std::string sockPath;
    std::vector<sd_bus*> conns;
    sd_bus* bus = nullptr;
    std::thread worker;
    std::atomic<bool> running{false};
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<FakeBusCall> calls;

    static int filter(sd_bus_message* m, void* userdata, sd_bus_error*)
    {
        return static_cast<FakeBus*>(userdata)->handle(m);
    }

    static int parsePresent(sd_bus_message* m)
    {
        int present = -1;
        if (sd_bus_message_enter_container(m, 'a', "{oa{sa{sv}}}") <= 0)
        {
            return present;
        }
        while (sd_bus_message_enter_container(m, 'e', "oa{sa{sv}}") > 0)
        {
            const char* obj = nullptr;
            sd_bus_message_read_basic(m, 'o', &obj);
            sd_bus_message_enter_container(m, 'a', "{sa{sv}}");
            while (sd_bus_message_enter_container(m, 'e', "sa{sv}") > 0)
            {
                const char* iface = nullptr;
                sd_bus_message_read_basic(m, 's', &iface);
                sd_bus_message_enter_container(m, 'a', "{sv}");
                while (sd_bus_message_enter_container(m, 'e', "sv") > 0)
                {
                    const char* key = nullptr;
                    sd_bus_message_read_basic(m, 's', &key);
                    if (key != nullptr && std::string(key) == "Present")
                    {
                        int b = 0;
                        sd_bus_message_enter_container(m, 'v', "b");
                        sd_bus_message_read_basic(m, 'b', &b);
                        sd_bus_message_exit_container(m);
                        present = b;
                    }
                    else
                    {
                        sd_bus_message_skip(m, "v");
                    }
                    sd_bus_message_exit_container(m);
                }
                sd_bus_message_exit_container(m);
                sd_bus_message_exit_container(m);
            }
            sd_bus_message_exit_container(m);
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
        return present;
    }

    int handle(sd_bus_message* m)
    {
        uint8_t type = 0;
        if (sd_bus_message_get_type(m, &type) < 0 ||
            type != SD_BUS_MESSAGE_METHOD_CALL)
        {
            return 0;
        }
        const char* p = sd_bus_message_get_path(m);
        const char* i = sd_bus_message_get_interface(m);
        const char* mem = sd_bus_message_get_member(m);
        if (i != nullptr && std::string(i) == "org.freedesktop.DBus.Peer")
        {
            return 0;
        }
        if (i != nullptr && mem != nullptr &&
            std::string(i) == "org.freedesktop.DBus" &&
            std::string(mem) == "Hello")
        {
            return sd_bus_reply_method_return(m, "s", ":1.7");
        }

        FakeBusCall c;
        c.path = p ? p : "";
        c.interface = i ? i : "";
        c.member = mem ? mem : "";

        const char* s = nullptr;
        if (sd_bus_message_read_basic(m, 's', &s) > 0 && s != nullptr)
        {
            c.firstString = s;
        }
        sd_bus_message_rewind(m, 1);
        if (c.member == "Notify")
        {
            c.present = parsePresent(m);
        }

        {
            std::lock_guard<std::mutex> lock(mutex);
            calls.push_back(c);
        }
        cv.notify_all();

        if (c.member == "GetObject")
        {
            if (mapperFails)
            {
                return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_FAILED,
                                                  "mapper failed");
            }
            sd_bus_message* r = nullptr;
            sd_bus_message_new_method_return(m, &r);
            sd_bus_message_open_container(r, 'a', "{sas}");
            sd_bus_message_open_container(r, 'e', "sas");
            sd_bus_message_append(r, "s", inventoryService);
            sd_bus_message_open_container(r, 'a', "s");
            sd_bus_message_append(r, "s",
                                  "xyz.openbmc_project.Inventory.Manager");
            sd_bus_message_close_container(r);
            sd_bus_message_close_container(r);
            sd_bus_message_close_container(r);
            sd_bus_send(nullptr, r, nullptr);
            sd_bus_message_unref(r);
            return 1;
        }
        if (c.member == "Notify" && notifyFails)
        {
            return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_FAILED,
                                              "notify failed");
        }
        if (c.member == "IpmiSelAdd" && selFails)
        {
            return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_FAILED,
                                              "sel failed");
        }
        if (c.member == "StartUnit")
        {
            return sd_bus_reply_method_return(m, "o", "/job/1");
        }
        return sd_bus_reply_method_return(m, nullptr);
    }
};
