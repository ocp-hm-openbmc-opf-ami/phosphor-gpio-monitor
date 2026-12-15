gmock_dep = dependency('gmock', disabler: true, required: build_tests)
gtest_dep = dependency(
    'gtest',
    main: true,
    disabler: true,
    required: build_tests,
)
if not gtest_dep.found() or not gmock_dep.found()
    gtest_proj = import('cmake').subproject('googletest', required: false)
    if gtest_proj.found()
        gtest_dep = declare_dependency(
            dependencies: [
                dependency('threads'),
                gtest_proj.dependency('gtest'),
                gtest_proj.dependency('gtest_main'),
            ],
        )
        gmock_dep = gtest_proj.dependency('gmock')
    else
        assert(
            not get_option('tests').enabled(),
            'Googletest is required if tests are enabled',
        )
    endif
endif

test(
    'evdev_monitor_test',
    executable(
        'evdev_monitor_test',
        'evdev_monitor_test.cpp',
        dependencies: [
            gmock_dep,
            gtest_dep,
            libevdev,
            libsystemd,
            phosphor_dbus_interfaces,
            phosphor_logging,
            sdbusplus,
        ],
        implicit_include_directories: false,
        include_directories: '..',
        link_with: [libevdev_o, libmonitor_o],
    ),
)

test(
    'gpio_mon_test',
    executable(
        'gpio_mon_test',
        'gpio_mon_test.cpp',
        '../gpioMon.cpp',
        '../gpioCallbackHandler.cpp',
        dependencies: [
            gmock_dep,
            gtest_dep,
            libgpiod.partial_dependency(compile_args: true, includes: true),
            libsystemd,
            nlohmann_json_dep,
            phosphor_dbus_interfaces,
            phosphor_logging,
            sdbusplus,
            boost_dep,
        ],
        cpp_args: boost_args,
        implicit_include_directories: false,
        include_directories: '..',
    ),
)

test(
    'multi_presence_test',
    executable(
        'multi_presence_test',
        'multi_presence_test.cpp',
        '../multi-presence/gpio_presence.cpp',
        dependencies: [
            gmock_dep,
            gtest_dep,
            libgpiod.partial_dependency(compile_args: true, includes: true),
            libsystemd,
            nlohmann_json_dep,
            phosphor_dbus_interfaces,
            phosphor_logging,
            sdbusplus,
            boost_dep,
        ],
        cpp_args: boost_args,
        implicit_include_directories: false,
        include_directories: '..',
    ),
)

test(
    'evdev_fake_test',
    executable(
        'evdev_fake_test',
        'evdev_fake_test.cpp',
        '../presence/gpio_presence.cpp',
        dependencies: [
            gmock_dep,
            gtest_dep,
            libevdev,
            libsystemd,
            phosphor_dbus_interfaces,
            phosphor_logging,
            sdbusplus,
        ],
        implicit_include_directories: false,
        include_directories: '..',
        link_with: [libevdev_o, libmonitor_o],
    ),
)

test(
    'presence_service_test',
    executable(
        'presence_service_test',
        'presence_service_test.cpp',
        '../presence/gpio_presence.cpp',
        dependencies: [
            gmock_dep,
            gtest_dep,
            libevdev,
            libsystemd,
            phosphor_dbus_interfaces,
            phosphor_logging,
            sdbusplus,
        ],
        implicit_include_directories: false,
        include_directories: '..',
        link_with: [libevdev_o],
    ),
)

mainapp_o = static_library(
    'mainapp_o',
    '../mainapp.cpp',
    cpp_args: ['-Dmain=phosphor_gpio_monitor_main'],
    dependencies: [cli11_dep, libevdev, libsystemd, phosphor_logging, sdbusplus],
    implicit_include_directories: false,
    include_directories: '..',
)

test(
    'mainapp_test',
    executable(
        'mainapp_test',
        'mainapp_test.cpp',
        dependencies: [
            gmock_dep,
            gtest_dep,
            libevdev,
            libsystemd,
            phosphor_dbus_interfaces,
            phosphor_logging,
            sdbusplus,
        ],
        implicit_include_directories: false,
        include_directories: '..',
        link_with: [mainapp_o, libevdev_o, libmonitor_o],
    ),
)

test(
    'utest',
    executable(
        'utest',
        'utest.cpp',
        dependencies: [gmock_dep, gtest_dep, libevdev, sdbusplus],
        implicit_include_directories: false,
        include_directories: '..',
        link_with: [libevdev_o, libmonitor_o],
    ),
)

test(
    'mainapp_daemon_test',
    executable(
        'mainapp_daemon_test',
        'mainapp_daemon_test.cpp',
        dependencies: [gmock_dep, gtest_dep],
        implicit_include_directories: false,
    ),
    env: {'GPIO_MONITOR_BIN': phosphor_gpio_monitor.full_path()},
    depends: phosphor_gpio_monitor,
)
