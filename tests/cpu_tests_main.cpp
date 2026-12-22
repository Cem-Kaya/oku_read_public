// Unified headless CPU test runner. Keeps individual CTest suite names via
// --suite <name> while compiling and linking all core unit tests once.
#include <cstdio>
#include <string_view>

int okuread_suite_core_main();
int okuread_suite_native_workflow_main();
int okuread_suite_worker_metrics_adapter_main();
int okuread_suite_verified_file_main();
int okuread_suite_native_capture_exposure_main();
int okuread_suite_native_report_issue_main();
int okuread_suite_native_snapshot_decoder_main();
int okuread_suite_native_reading_blocks_main();
int okuread_suite_native_drawing_plan_main();
int okuread_suite_native_snapshot_wire_main();
int okuread_suite_native_report_image_main();
int okuread_suite_native_control_placement_main();
#ifdef _WIN32
int okuread_suite_setup_models_main();
#endif

namespace {
struct Suite {
    const char* name;
    int (*run)();
};

constexpr Suite suites[] = {
    {"core", okuread_suite_core_main},
    {"native_workflow", okuread_suite_native_workflow_main},
    {"worker_metrics_adapter", okuread_suite_worker_metrics_adapter_main},
    {"verified_file", okuread_suite_verified_file_main},
    {"native_capture_exposure", okuread_suite_native_capture_exposure_main},
    {"native_report_issue", okuread_suite_native_report_issue_main},
    {"native_snapshot_decoder", okuread_suite_native_snapshot_decoder_main},
    {"native_reading_blocks", okuread_suite_native_reading_blocks_main},
    {"native_drawing_plan", okuread_suite_native_drawing_plan_main},
    {"native_snapshot_wire", okuread_suite_native_snapshot_wire_main},
    {"native_report_image", okuread_suite_native_report_image_main},
    {"native_control_placement", okuread_suite_native_control_placement_main},
#ifdef _WIN32
    {"setup_models", okuread_suite_setup_models_main},
#endif
};
} // namespace

int main(int argc, char** argv) {
    if (argc == 1) return okuread_suite_core_main();
    if (argc == 3 && std::string_view(argv[1]) == "--suite") {
        const std::string_view target = argv[2];
        for (const auto& suite : suites) {
            if (target == suite.name) return suite.run();
        }
        std::fprintf(stderr, "Unknown CPU test suite: %s\n", argv[2]);
        return 2;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--all") {
        int failed = 0;
        for (const auto& suite : suites) {
            if (suite.run() != 0) ++failed;
        }
        return failed ? 1 : 0;
    }
    std::fprintf(stderr, "Usage: oku_read_tests [--suite <name> | --all]\n");
    return 2;
}
