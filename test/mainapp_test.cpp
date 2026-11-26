// Drives the phosphor-gpio-monitor entry point (mainapp.cpp compiled with
// main renamed) against a FIFO device and a fake libevdev.
#include <dlfcn.h>
#include <fcntl.h>
#include <libevdev/libevdev.h>
#include <linux/input.h>
#include <sys/stat.h>
#include <systemd/sd-event.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <deque>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

int phosphor_gpio_monitor_main(int argc, char** argv);

struct libevdev
{
    int dummy = 0;
};

namespace
{
std::deque<input_event> pending;
} // namespace

extern "C"
{
int libevdev_new_from_fd(int, struct libevdev** dev)
{
    *dev = new libevdev{};
    return 0;
}

void libevdev_free(struct libevdev* dev)
{
    delete dev;
}

int libevdev_next_event(struct libevdev*, unsigned int, struct input_event* ev)
{
    if (pending.empty())
    {
        return -EAGAIN;
    }
    *ev = pending.front();
    pending.pop_front();
    return 0;
}

int libevdev_fetch_event_value(const struct libevdev*, unsigned int,
                               unsigned int, int*)
{
    return 0;
}
}

namespace
{
int forcedDefaultRc = 0;
int forcedRunRc = 0;
} // namespace

// Interpose sd-event entry points; defer to libsystemd unless a failure is
// forced by the test.
extern "C"
{
int sd_event_default(sd_event** e)
{
    if (forcedDefaultRc < 0)
    {
        return forcedDefaultRc;
    }
    using Fn = int (*)(sd_event**);
    static auto real =
        reinterpret_cast<Fn>(dlsym(RTLD_NEXT, "sd_event_default"));
    return real(e);
}

int sd_event_run(sd_event* e, uint64_t usec)
{
    if (forcedRunRc < 0)
    {
        return forcedRunRc;
    }
    using Fn = int (*)(sd_event*, uint64_t);
    static auto real = reinterpret_cast<Fn>(dlsym(RTLD_NEXT, "sd_event_run"));
    return real(e, usec);
}
}

class MainAppTest : public ::testing::Test
{
  protected:
    std::string fifoPath;

    void SetUp() override
    {
        pending.clear();
        forcedDefaultRc = 0;
        forcedRunRc = 0;
        fifoPath = "/tmp/mainapp_fifo_" + std::to_string(::getpid());
        ASSERT_EQ(0, mknod(fifoPath.c_str(), S_IFIFO | 0600, 0));
    }

    void TearDown() override
    {
        ::remove(fifoPath.c_str());
    }

    int run(std::vector<std::string> args)
    {
        args.insert(args.begin(), "phosphor-gpio-monitor");
        std::vector<char*> argv;
        for (auto& a : args)
        {
            argv.push_back(a.data());
        }
        return phosphor_gpio_monitor_main(static_cast<int>(argv.size()),
                                          argv.data());
    }
};

TEST_F(MainAppTest, EventCreationFailureReturnsError)
{
    forcedDefaultRc = -ENOMEM;
    EXPECT_EQ(-ENOMEM, run({"-p", fifoPath, "-k", "5", "-r", "1", "-t", ""}));
}

TEST_F(MainAppTest, EventLoopFailureReturnsError)
{
    forcedRunRc = -EIO;
    EXPECT_EQ(-EIO, run({"-p", fifoPath, "-k", "5", "-r", "1", "-t", ""}));
}

TEST_F(MainAppTest, MissingRequiredOptionsReturnsParseError)
{
    EXPECT_NE(0, run({}));
}

TEST_F(MainAppTest, MissingTargetOptionReturnsParseError)
{
    EXPECT_NE(0, run({"-p", fifoPath, "-k", "5", "-r", "1"}));
}

TEST_F(MainAppTest, HelpFlagReturnsZero)
{
    EXPECT_EQ(0, run({"--help"}));
}

TEST_F(MainAppTest, MatchingKeyEventCompletesAndReturnsZero)
{
    input_event ev{};
    ev.type = EV_KEY;
    ev.code = 5;
    ev.value = 1;
    pending.push_back(ev);

    std::thread writer([this] {
        for (int i = 0; i < 2000; ++i)
        {
            int fd = ::open(fifoPath.c_str(), O_WRONLY | O_NONBLOCK);
            if (fd >= 0)
            {
                char c = 'x';
                EXPECT_EQ(1, ::write(fd, &c, 1));
                ::close(fd);
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    // Empty target: no systemd call is made when the key is seen
    int rc = run({"-p", fifoPath, "-k", "5", "-r", "1", "-t", ""});
    writer.join();
    EXPECT_EQ(0, rc);
    EXPECT_TRUE(pending.empty());
}
