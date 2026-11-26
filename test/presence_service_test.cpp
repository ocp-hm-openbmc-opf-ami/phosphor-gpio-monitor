#include "fake_bus.hpp"
#include "presence/gpio_presence.hpp"
#include "xyz/openbmc_project/Common/error.hpp"

#include <string>

#include <gtest/gtest.h>

using sdbusplus::xyz::openbmc_project::Common::Error::InternalFailure;

class PresenceGetServiceTest : public ::testing::Test
{
  protected:
    FakeBus fakeBus;

    void SetUp() override
    {
        if (!fakeBus.start())
        {
            GTEST_SKIP() << "no usable D-Bus";
        }
    }
};

TEST(FakeBusSelfTest, StartsWithoutSkip)
{
    FakeBus fb;
    ASSERT_TRUE(fb.start());
    auto bus = sdbusplus::bus::new_default();
    auto m = bus.new_method_call(
        "org.freedesktop.systemd1", "/org/freedesktop/systemd1",
        "org.freedesktop.systemd1.Manager", "StartUnit");
    m.append("x.service", "replace");
    bus.call_noreply(m);
    ASSERT_TRUE(fb.waitForCalls("StartUnit", 1));
}

TEST_F(PresenceGetServiceTest, ReturnsServiceFromMapper)
{
    auto bus = sdbusplus::bus::new_default();
    EXPECT_EQ(FakeBus::inventoryService,
              phosphor::gpio::presence::getService(
                  "/xyz/openbmc_project/inventory",
                  "xyz.openbmc_project.Inventory.Manager", bus));
    auto c = fakeBus.callsFor("GetObject");
    ASSERT_EQ(1u, c.size());
    EXPECT_EQ("/xyz/openbmc_project/inventory", c[0].firstString);
}

TEST_F(PresenceGetServiceTest, MapperErrorThrowsInternalFailure)
{
    fakeBus.mapperFails = true;
    auto bus = sdbusplus::bus::new_default();
    EXPECT_THROW(phosphor::gpio::presence::getService(
                     "/xyz/openbmc_project/inventory",
                     "xyz.openbmc_project.Inventory.Manager", bus),
                 InternalFailure);
}
