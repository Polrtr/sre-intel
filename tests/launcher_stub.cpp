#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

namespace {
std::string env(const char* name) {
    const char* value = std::getenv(name);
    return value == nullptr ? std::string("<unset>") : std::string(value);
}
}

int main(int argc, char** argv) {
    const std::string log_path = env("SRE_TEST_LOG");
    if (log_path == "<unset>") {
        std::cerr << "SRE_TEST_LOG was not provided\n";
        return 90;
    }

    std::ofstream log(log_path, std::ios::binary | std::ios::trunc);
    if (!log) {
        std::cerr << "Could not open test log\n";
        return 91;
    }

    log << "ARGC=" << argc << "\n";
    for (int i = 0; i < argc; ++i) {
        log << "ARG" << i << "=" << argv[i] << "\n";
    }

    const char* names[] = {
        "LARP_GAME_DIR", "LARP_LANGUAGE", "LARP_RESOLUTION",
        "LARP_NATIVE_OUTPUT", "LARP_NATIVE_SIZE", "LARP_UPSCALER",
        "LARP_UPSCALER_SCALE", "LARP_FRAME_RATE", "LARP_TEXTURE_DETAIL",
        "LARP_FRAME_GENERATION", "LARP_SHARPENING", "LARP_REFLEX",
        "LARP_ANTILAG2", "LARP_DSTORAGE_WORKERS",
        "LARP_DSTORAGE_FILE_READS", "LARP_DSTORAGE_STAGING_MB",
        "LARP_SKIP_INTRO", "LARP_SKIP_BINK"
    };
    for (const char* name : names) {
        log << "ENV " << name << "=" << env(name) << "\n";
    }

    const std::string settings_path = env("SRE_TEST_SETTINGS_PATH");
    if (settings_path != "<unset>") {
        std::ifstream settings(settings_path, std::ios::binary);
        log << "SETTINGS_BEGIN\n";
        if (settings) {
            log << settings.rdbuf();
        } else {
            log << "<missing>";
        }
        log << "\nSETTINGS_END\n";

        if (env("SRE_TEST_MUTATE_SETTINGS") == "1") {
            std::ofstream mutate(settings_path, std::ios::binary | std::ios::app);
            mutate << "\n; simulated F10 change made by the runtime\n";
        }
    }

    log.flush();
    if (!log.good()) {
        std::cerr << "Could not write test log\n";
        return 92;
    }

    const std::string exit_code = env("SRE_TEST_EXIT_CODE");
    if (exit_code != "<unset>") {
        try {
            const int parsed = std::stoi(exit_code);
            if (parsed >= 0 && parsed <= 255) {
                return parsed;
            }
        } catch (...) {
            return 93;
        }
    }
    return 0;
}