#include "monitor.hpp"
#include "xyz/openbmc_project/Common/error.hpp"

#include <sys/stat.h>
#include <sys/types.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include <gtest/gtest.h>

using namespace phosphor::gpio;
using sdbusplus::xyz::openbmc_project::Common::Error::InternalFailure;

class EvdevMonitorTest : public ::testing::Test
{
  protected:
    sd_event* rawEvents = nullptr;
    std::string fifoPath =
        "/tmp/evdev_monitor_fifo_" + std::to_string(::getpid());
    std::string filePath =
        "/tmp/evdev_monitor_file_" + std::to_string(::getpid());
    const std::string noTarget;

    void SetUp() override
    {
        ASSERT_GE(sd_event_new(&rawEvents), 0);
    }

    void TearDown() override
    {
        ::remove(fifoPath.c_str());
        ::remove(filePath.c_str());
    }
};

TEST_F(EvdevMonitorTest, MissingDeviceThrowsInternalFailure)
{
    EventPtr ev{rawEvents};
    EXPECT_THROW(Monitor("/nonexistent/gpio/device", 1, 1, noTarget, ev, false),
                 InternalFailure);
}

TEST_F(EvdevMonitorTest, NonEvdevDeviceFailsInitialization)
{
    ASSERT_EQ(0, mknod(fifoPath.c_str(), S_IFIFO | 0600, 0));
    EventPtr ev{rawEvents};
    EXPECT_THROW(Monitor(fifoPath, 1, 1, noTarget, ev, false), InternalFailure);
}

TEST_F(EvdevMonitorTest, RegularFileCannotBeRegisteredWithEventLoop)
{
    FILE* f = ::fopen(filePath.c_str(), "w");
    ASSERT_NE(f, nullptr);
    ::fclose(f);
    EventPtr ev{rawEvents};
    EXPECT_THROW(Monitor(filePath, 1, 1, noTarget, ev, false,
                         Monitor::processEvents, false),
                 InternalFailure);
}
