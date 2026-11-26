// Tests for GpioMonitor and the callback handlers. libgpiod is replaced by
// fakes defined in this binary, so no real GPIO hardware is needed.
#include "fake_bus.hpp"
#include "gpioMon.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <boost/asio/io_context.hpp>

#include <new>
#include <string>
#include <utility>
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
    int releaseCalls = 0;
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

int gpiod_line_request_input(struct gpiod_line*, const char*)
{
    return 0;
}

void gpiod_line_release(struct gpiod_line*)
{
    fake.releaseCalls++;
}
}

using phosphor::gpio::gpioMaskMap;
using phosphor::gpio::GpioMonitor;
using Targets = std::map<std::string, std::vector<std::string>>;

class GpioMonTest : public ::testing::Test
{
  protected:
    static constexpr auto hookName = "UnitTestHook";
    static constexpr auto pin = "TEST_PIN";

    boost::asio::io_context io;
    gpiod_line_request_config config{};
    std::vector<std::pair<std::string, std::string>> calls;

    void SetUp() override
    {
        fake = FakeGpiod{};
        ASSERT_EQ(0, ::pipe2(fake.pipeFds, O_NONBLOCK));
        gpioMaskMap[pin] = 0;
        callbackHook[hookName] = [this](std::string g, std::string e) {
            calls.emplace_back(std::move(g), std::move(e));
        };
    }

    void TearDown() override
    {
        callbackHook.erase(hookName);
        gpioMaskMap.erase(pin);
        ::close(fake.pipeFds[0]);
        ::close(fake.pipeFds[1]);
    }

    void send(char c)
    {
        ASSERT_EQ(1, ::write(fake.pipeFds[1], &c, 1));
    }

    std::unique_ptr<GpioMonitor> make(bool cont, const std::string& hook,
                                      const Targets& targets = {})
    {
        return std::make_unique<GpioMonitor>(
            reinterpret_cast<gpiod_line*>(0x1), config, io, Targets{}, targets,
            "line-msg", cont, pin, hook, "gpio-name");
    }
};

TEST_F(GpioMonTest, RisingEdgeInvokesHookWithRising)
{
    auto mon = make(false, hookName);
    send('R');
    io.run();
    ASSERT_EQ(1u, calls.size());
    EXPECT_EQ("gpio-name", calls[0].first);
    EXPECT_EQ("RISING", calls[0].second);
}

TEST_F(GpioMonTest, FallingEdgeInvokesHookWithFalling)
{
    auto mon = make(false, hookName);
    send('F');
    io.run();
    ASSERT_EQ(1u, calls.size());
    EXPECT_EQ("FALLING", calls[0].second);
}

TEST_F(GpioMonTest, UnknownHookIsIgnored)
{
    auto mon = make(false, "NoSuchHook");
    send('R');
    io.run();
    EXPECT_TRUE(calls.empty());
    EXPECT_EQ(1, fake.readCalls);
}

TEST_F(GpioMonTest, ReadFailureSkipsHook)
{
    fake.readRc = -1;
    auto mon = make(false, hookName);
    send('R');
    io.run();
    EXPECT_TRUE(calls.empty());
    EXPECT_EQ(1, fake.readCalls);
}

TEST_F(GpioMonTest, ContinueRunReschedulesAndHandlesSecondEvent)
{
    auto mon = make(true, hookName);
    send('R');
    io.run_one();
    ASSERT_EQ(1u, calls.size());
    send('F');
    io.run_one();
    ASSERT_EQ(2u, calls.size());
    EXPECT_EQ("RISING", calls[0].second);
    EXPECT_EQ("FALLING", calls[1].second);
}

TEST_F(GpioMonTest, KeepMaskDefersHandlingUntilMaskCleared)
{
    gpioMaskMap[pin] = KEEP_GPIO_MASK;
    auto mon = make(false, hookName);
    send('R');
    io.run_one();
    EXPECT_EQ(0, fake.readCalls);
    EXPECT_TRUE(calls.empty());

    gpioMaskMap[pin] = NO_GPIO_MASK;
    io.run_one();
    EXPECT_EQ(1, fake.readCalls);
    ASSERT_EQ(1u, calls.size());
}

TEST_F(GpioMonTest, MaskIntervalTimerReschedulesEventHandler)
{
    gpioMaskMap[pin] = 1;
    auto mon = make(true, hookName);
    send('R');
    io.run_one();
    ASSERT_EQ(1u, calls.size());

    // Timer fires after the mask interval and re-arms the event wait
    send('F');
    for (int i = 0; i < 5 && calls.size() < 2; ++i)
    {
        io.run_one();
    }
    ASSERT_EQ(2u, calls.size());
    EXPECT_EQ("FALLING", calls[1].second);
}

TEST_F(GpioMonTest, MaskTimerPendingWhenMonitorDestroyed)
{
    gpioMaskMap[pin] = 5;
    {
        auto mon = make(true, hookName);
        send('R');
        io.run_one();
        EXPECT_EQ(1u, calls.size());
    }
    // Destroying the monitor cancels the timer; the handler sees an error
    io.restart();
    io.run();
    EXPECT_EQ(1u, calls.size());
}

TEST_F(GpioMonTest, DestroyedMonitorAbortsPendingWaitWithoutHandling)
{
    // Storage outlives the monitor so the aborted handler can still log
    alignas(GpioMonitor) static unsigned char storage[sizeof(GpioMonitor)];
    auto* mon = new (storage)
        GpioMonitor(reinterpret_cast<gpiod_line*>(0x1), config, io, Targets{},
                    Targets{}, "line-msg", false, pin, hookName, "gpio-name");
    send('R');
    mon->~GpioMonitor();
    io.run();
    EXPECT_EQ(0, fake.readCalls);
    EXPECT_TRUE(calls.empty());
}

TEST_F(GpioMonTest, LineRequestFailureDoesNotMonitor)
{
    fake.requestRc = -1;
    auto mon = make(false, hookName);
    send('R');
    io.poll();
    EXPECT_EQ(1, fake.requestCalls);
    EXPECT_EQ(0, fake.readCalls);
    EXPECT_TRUE(calls.empty());
}

TEST_F(GpioMonTest, MissingEventFdDoesNotMonitor)
{
    fake.useFd = false;
    auto mon = make(false, hookName);
    send('R');
    io.poll();
    EXPECT_EQ(1, fake.requestCalls);
    EXPECT_EQ(0, fake.readCalls);
}

TEST_F(GpioMonTest, NegativeInitialValueStillMonitors)
{
    fake.value = -1;
    auto mon = make(false, hookName);
    send('R');
    io.run();
    ASSERT_EQ(1u, calls.size());
}

TEST_F(GpioMonTest, InitialStateWithoutMatchingTargetsMonitors)
{
    fake.value = 1;
    Targets targets{{"INIT_LOW", {"unused.target"}}};
    auto mon = make(false, hookName, targets);
    send('R');
    io.run();
    ASSERT_EQ(1u, calls.size());

    fake.value = 0;
    io.restart();
    Targets other{{"INIT_HIGH", {"unused.target"}}};
    auto mon2 = make(false, hookName, other);
    send('F');
    io.run();
    EXPECT_EQ(2u, calls.size());
}

TEST_F(GpioMonTest, RisingEventWithOnlyFallingTargetsStartsNothing)
{
    Targets targets{{"FALLING", {}}};
    auto mon = make(false, hookName, targets);
    send('R');
    io.run();
    ASSERT_EQ(1u, calls.size());
    EXPECT_EQ("RISING", calls[0].second);
}

TEST_F(GpioMonTest, FallingEventWithEmptyRisingTargetsStartsNothing)
{
    Targets targets{{"RISING", {}}};
    auto mon = make(false, hookName, targets);
    send('F');
    io.run();
    ASSERT_EQ(1u, calls.size());
    EXPECT_EQ("FALLING", calls[0].second);
}

TEST(GpioCallbackHandler, TestInterruptHookIsRegisteredAndPrints)
{
    auto it = callbackHook.find("TestInterrupt");
    ASSERT_NE(it, callbackHook.end());
    testing::internal::CaptureStdout();
    it->second("GPIO_A", "RISING");
    EXPECT_EQ("TestInterrupt::GPIO_A, RISING\n",
              testing::internal::GetCapturedStdout());
}

TEST(GpioCallbackHandler, InterruptHandlerPrintsNames)
{
    testing::internal::CaptureStdout();
    gpioInterruptHandler("X", "FALLING");
    EXPECT_EQ("TestInterrupt::X, FALLING\n",
              testing::internal::GetCapturedStdout());
}

class GpioMonBusTest : public GpioMonTest
{
  protected:
    FakeBus fakeBus;

    void SetUp() override
    {
        GpioMonTest::SetUp();
        if (!fakeBus.start())
        {
            GTEST_SKIP() << "no usable D-Bus";
        }
    }

    std::unique_ptr<GpioMonitor> makeWith(const Targets& target,
                                          const Targets& targets, bool cont)
    {
        return std::make_unique<GpioMonitor>(
            reinterpret_cast<gpiod_line*>(0x1), config, io, target, targets,
            "line-msg", cont, pin, hookName, "gpio-name");
    }
};

TEST_F(GpioMonBusTest, AddIpmiSelFailureIsReportedNotThrown)
{
    fakeBus.selFails = true;
    EXPECT_NO_THROW(addIpmiSel("g", "RISING"));
    EXPECT_EQ(1u, fakeBus.callsFor("IpmiSelAdd").size());
}

TEST_F(GpioMonBusTest, ConfiguredTargetStartsSystemdUnitOnEvent)
{
    auto mon = makeWith({{"unit", {"x.service"}}}, {}, false);
    send('R');
    io.run();
    ASSERT_TRUE(fakeBus.waitForCalls("StartUnit", 1));
    auto c = fakeBus.callsFor("StartUnit");
    EXPECT_EQ("/org/freedesktop/systemd1", c[0].path);
    EXPECT_EQ("org.freedesktop.systemd1.Manager", c[0].interface);
}

TEST_F(GpioMonBusTest, RisingTargetsStartEachUnit)
{
    auto mon = makeWith({}, {{"RISING", {"a.service", "b.service"}}}, false);
    send('R');
    io.run();
    ASSERT_TRUE(fakeBus.waitForCalls("StartUnit", 2));
    auto c = fakeBus.callsFor("StartUnit");
    ASSERT_EQ(2u, c.size());
    EXPECT_EQ("a.service", c[0].firstString);
    EXPECT_EQ("b.service", c[1].firstString);
    ASSERT_EQ(1u, calls.size());
    EXPECT_EQ("RISING", calls[0].second);
}

TEST_F(GpioMonBusTest, FallingTargetsStartEachUnit)
{
    auto mon = makeWith(
        {}, {{"FALLING", {"down.service"}}, {"RISING", {"up.service"}}}, false);
    send('F');
    io.run();
    ASSERT_TRUE(fakeBus.waitForCalls("StartUnit", 1));
    auto c = fakeBus.callsFor("StartUnit");
    ASSERT_EQ(1u, c.size());
    EXPECT_EQ("down.service", c[0].firstString);
}

TEST_F(GpioMonBusTest, InitHighTargetsStartedWhenLineIsHigh)
{
    fake.value = 1;
    auto mon = makeWith(
        {}, {{"INIT_HIGH", {"high.service"}}, {"INIT_LOW", {"low.service"}}},
        false);
    ASSERT_TRUE(fakeBus.waitForCalls("StartUnit", 1));
    auto c = fakeBus.callsFor("StartUnit");
    ASSERT_EQ(1u, c.size());
    EXPECT_EQ("high.service", c[0].firstString);
}

TEST_F(GpioMonBusTest, InitLowTargetsStartedWhenLineIsLow)
{
    fake.value = 0;
    auto mon = makeWith(
        {}, {{"INIT_HIGH", {"high.service"}}, {"INIT_LOW", {"low.service"}}},
        false);
    ASSERT_TRUE(fakeBus.waitForCalls("StartUnit", 1));
    auto c = fakeBus.callsFor("StartUnit");
    ASSERT_EQ(1u, c.size());
    EXPECT_EQ("low.service", c[0].firstString);
}

TEST_F(GpioMonBusTest, PowerOffSetsRequestedPowerTransition)
{
    powerOff("g", "RISING");
    ASSERT_TRUE(fakeBus.waitForCalls("Set", 1));
    auto c = fakeBus.callsFor("Set");
    EXPECT_EQ(pwrStateObjPath, c[0].path);
    EXPECT_EQ(PROP_INTF, c[0].interface);
    EXPECT_EQ(pwrStateIface, c[0].firstString);
}

TEST_F(GpioMonBusTest, HostResetSetsRequestedHostTransition)
{
    hostReset("g", "FALLING");
    ASSERT_TRUE(fakeBus.waitForCalls("Set", 1));
    auto c = fakeBus.callsFor("Set");
    EXPECT_EQ(hostStatePath, c[0].path);
    EXPECT_EQ(hostStateIntf, c[0].firstString);
}

TEST_F(GpioMonBusTest, AddIpmiSelCallsIpmiSelAdd)
{
    addIpmiSel("g", "RISING");
    ASSERT_TRUE(fakeBus.waitForCalls("IpmiSelAdd", 1));
    auto c = fakeBus.callsFor("IpmiSelAdd");
    EXPECT_EQ(ipmiObjPath, c[0].path);
    EXPECT_EQ(ipmiIntf, c[0].interface);
    EXPECT_EQ("IPMI generated SEL Entry", c[0].firstString);
}
