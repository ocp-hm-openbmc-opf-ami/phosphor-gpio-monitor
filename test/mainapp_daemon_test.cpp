// Runs the real phosphor-gpio-monitor executable as a child process and
// checks its command line handling. Only paths that terminate normally are
// exercised so that the child flushes its coverage data on exit.
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdlib>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{
int runDaemon(const std::vector<std::string>& args)
{
    const char* exe = std::getenv("GPIO_MONITOR_BIN");
    if (exe == nullptr)
    {
        return -1000;
    }
    pid_t pid = ::fork();
    if (pid == 0)
    {
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(exe));
        for (const auto& a : args)
        {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        int nul = ::open("/dev/null", O_WRONLY);
        if (nul >= 0)
        {
            ::dup2(nul, STDOUT_FILENO);
            ::dup2(nul, STDERR_FILENO);
        }
        ::execv(exe, argv.data());
        ::_exit(127);
    }
    int status = 0;
    ::waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
} // namespace

TEST(MainAppDaemon, HelpExitsZero)
{
    if (std::getenv("GPIO_MONITOR_BIN") == nullptr)
    {
        GTEST_SKIP() << "daemon path not provided";
    }
    EXPECT_EQ(0, runDaemon({"--help"}));
}

TEST(MainAppDaemon, MissingOptionsExitsNonZero)
{
    if (std::getenv("GPIO_MONITOR_BIN") == nullptr)
    {
        GTEST_SKIP() << "daemon path not provided";
    }
    EXPECT_NE(0, runDaemon({}));
    EXPECT_NE(0, runDaemon({"-p", "/dev/null", "-k", "1"}));
}

TEST(MainAppDaemon, UnknownOptionExitsNonZero)
{
    if (std::getenv("GPIO_MONITOR_BIN") == nullptr)
    {
        GTEST_SKIP() << "daemon path not provided";
    }
    EXPECT_NE(0, runDaemon({"--bogus"}));
}
