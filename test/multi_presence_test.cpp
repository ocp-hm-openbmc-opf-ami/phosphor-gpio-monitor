// Tests for multi-presence GpioPresence using fake libgpiod and fake D-Bus
// services.
#include "fake_bus.hpp"
#include "multi-presence/gpio_presence.hpp"
#include "xyz/openbmc_project/Common/error.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
struct FakeGpiod
{
    int requestRc = 0;
    bool useFd = true;
    int value = 0;
    int readRc = 0;
    int pipeFds[2] = {-1, -1};
    int requestCalls = 0;
    int readCalls = 0;
};

FakeGpiod fake;
} // namespace

extern "C"
{
int gpiod_line_request(struct gpiod_line*,
                       const struct gpiod_line_request_config*, int)
{
    fake.requestCalls++;
    return fake.requestRc;
}

int gpiod_line_event_get_fd(struct gpiod_line*)
{
    return fake.useFd ? ::dup(fake.pipeFds[0]) : -1;
}

int gpiod_line_get_value(struct gpiod_line*)
{
    return fake.value;
}

int gpiod_line_event_read_fd(int fd, struct gpiod_line_event* ev)
{
    fake.readCalls++;
    if (fake.readRc < 0)
    {
        return fake.readRc;
    }
    char c = 0;
    if (::read(fd, &c, 1) != 1)
    {
        return -1;
    }
    ev->event_type = (c == 'R') ? GPIOD_LINE_EVENT_RISING_EDGE
                                : GPIOD_LINE_EVENT_FALLING_EDGE;
    return 0;
}
}

namespace phosphor::gpio
{
std::string getService(const std::string& path, const std::string& interface,
                       sdbusplus::bus_t& bus);
}

using phosphor::gpio::GpioPresence;
using sdbusplus::xyz::openbmc_project::Common::Error::InternalFailure;

class MultiPresenceTest : public ::testing::Test
{
  protected:
    FakeBus fakeBus;
    boost::asio::io_context io;
    gpiod_line_request_config config{};

    void SetUp() override
    {
        fake = FakeGpiod{};
        ASSERT_EQ(0, ::pipe2(fake.pipeFds, O_NONBLOCK));
        if (!fakeBus.start())
        {
            GTEST_SKIP() << "no usable D-Bus";
        }
    }

    void TearDown() override
    {
        ::close(fake.pipeFds[0]);
        ::close(fake.pipeFds[1]);
    }

    void send(char c)
    {
        ASSERT_EQ(1, ::write(fake.pipeFds[1], &c, 1));
    }

    std::unique_ptr<GpioPresence> make(
        const std::vector<std::string>& ifaces = {})
    {
        return std::make_unique<GpioPresence>(
            reinterpret_cast<gpiod_line*>(0x1), config, io,
            "/xyz/openbmc_project/inventory/system/card0", ifaces, "Card 0",
            "line-msg");
    }

    void runUntilNotifies(size_t count)
    {
        for (int i = 0; i < 6 && fakeBus.callsFor("Notify").size() < count; ++i)
        {
            io.run_one();
            fakeBus.waitForCalls("Notify", 0);
        }
        fakeBus.waitForCalls("Notify", count);
    }
};

TEST_F(MultiPresenceTest, InitialPresentValueIsPublished)
{
    fake.value = 1;
    auto p = make();
    ASSERT_TRUE(fakeBus.waitForCalls("Notify", 1));
    auto c = fakeBus.callsFor("Notify");
    EXPECT_EQ(1, c[0].present);
    EXPECT_EQ("/xyz/openbmc_project/inventory", c[0].path);
    EXPECT_EQ("xyz.openbmc_project.Inventory.Manager", c[0].interface);
}

TEST_F(MultiPresenceTest, InitialAbsentValueIsPublished)
{
    fake.value = 0;
    auto p = make({"xyz.openbmc_project.Inventory.Item.Cpu"});
    ASSERT_TRUE(fakeBus.waitForCalls("Notify", 1));
    EXPECT_EQ(0, fakeBus.callsFor("Notify")[0].present);
}

TEST_F(MultiPresenceTest, MapperCalledForInventoryManager)
{
    auto p = make();
    ASSERT_TRUE(fakeBus.waitForCalls("GetObject", 1));
    auto c = fakeBus.callsFor("GetObject");
    EXPECT_EQ("/xyz/openbmc_project/object_mapper", c[0].path);
    EXPECT_EQ("/xyz/openbmc_project/inventory", c[0].firstString);
}

TEST_F(MultiPresenceTest, BiasAndActiveLowFlagsStillMonitor)
{
    for (int flags : std::vector<int>{GPIOD_LINE_REQUEST_FLAG_BIAS_DISABLE,
                                      GPIOD_LINE_REQUEST_FLAG_BIAS_PULL_UP,
                                      GPIOD_LINE_REQUEST_FLAG_BIAS_PULL_DOWN,
                                      GPIOD_LINE_REQUEST_FLAG_ACTIVE_LOW |
                                          GPIOD_LINE_REQUEST_FLAG_BIAS_PULL_UP})
    {
        config.flags = flags;
        size_t before = fakeBus.callsFor("Notify").size();
        auto p = make();
        EXPECT_TRUE(fakeBus.waitForCalls("Notify", before + 1));
    }
    EXPECT_EQ(4, fake.requestCalls);
}

TEST_F(MultiPresenceTest, RisingEventPublishesPresent)
{
    fake.value = 0;
    auto p = make();
    ASSERT_TRUE(fakeBus.waitForCalls("Notify", 1));
    send('R');
    runUntilNotifies(2);
    auto c = fakeBus.callsFor("Notify");
    ASSERT_EQ(2u, c.size());
    EXPECT_EQ(1, c[1].present);
}

TEST_F(MultiPresenceTest, FallingEventPublishesAbsentAndReschedules)
{
    fake.value = 1;
    auto p = make();
    send('F');
    runUntilNotifies(2);
    send('R');
    runUntilNotifies(3);
    auto c = fakeBus.callsFor("Notify");
    ASSERT_EQ(3u, c.size());
    EXPECT_EQ(0, c[1].present);
    EXPECT_EQ(1, c[2].present);
}

TEST_F(MultiPresenceTest, ReadFailureDoesNotPublish)
{
    auto p = make();
    ASSERT_TRUE(fakeBus.waitForCalls("Notify", 1));
    fake.readRc = -1;
    send('R');
    io.run_one();
    EXPECT_EQ(1, fake.readCalls);
    EXPECT_EQ(1u, fakeBus.callsFor("Notify").size());
}

TEST_F(MultiPresenceTest, RequestFailureSkipsPublishing)
{
    fake.requestRc = -1;
    auto p = make();
    EXPECT_EQ(1, fake.requestCalls);
    EXPECT_TRUE(fakeBus.callsFor("Notify").empty());
}

TEST_F(MultiPresenceTest, MissingEventFdSkipsPublishing)
{
    fake.useFd = false;
    auto p = make();
    EXPECT_TRUE(fakeBus.callsFor("Notify").empty());
}

TEST_F(MultiPresenceTest, MoveConstructedObjectKeepsHandlingEvents)
{
    auto a = make();
    ASSERT_TRUE(fakeBus.waitForCalls("Notify", 1));
    auto b = std::make_unique<GpioPresence>(std::move(*a));
    send('R');
    runUntilNotifies(2);
    EXPECT_EQ(2u, fakeBus.callsFor("Notify").size());
    EXPECT_EQ(1, fakeBus.callsFor("Notify")[1].present);
}

TEST_F(MultiPresenceTest, MapperFailureThrowsInternalFailure)
{
    fakeBus.mapperFails = true;
    EXPECT_THROW(make(), InternalFailure);
}

TEST_F(MultiPresenceTest, InventoryNotifyFailureThrowsInternalFailure)
{
    fakeBus.notifyFails = true;
    EXPECT_THROW(make(), InternalFailure);
}

TEST_F(MultiPresenceTest, GetServiceReturnsMapperService)
{
    auto bus = sdbusplus::bus::new_default();
    EXPECT_EQ(FakeBus::inventoryService,
              phosphor::gpio::getService(
                  "/xyz/openbmc_project/inventory",
                  "xyz.openbmc_project.Inventory.Manager", bus));
}
