#include "sre/framebuffer.hpp"
#include "sre/memory.hpp"
#include "sre/translation.hpp"

#include <exception>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>

namespace {

bool submit(sre::CommandTranslator& translator,
            sre::SoftwareCommandExecutor& executor,
            const sre::ApiCommand& command) {
    sre::RenderCommand translated;
    const sre::TranslationResult result =
        translator.translate(command, translated);
    if (!result.success) {
        std::cerr << "Translation error: " << result.message << '\n';
        return false;
    }
    return executor.execute(translated);
}

} // namespace

int main(int argc, char** argv) {
    try {
        int width = 640;
        int height = 360;
        std::string output = "sre-intel-output.ppm";
        bool memory_report = false;

        for (int i = 1; i < argc; ++i) {
            const std::string argument = argv[i];
            if (argument == "--memory-report") {
                memory_report = true;
            } else if (argument == "--width" && i + 1 < argc) {
                width = std::stoi(argv[++i]);
            } else if (argument == "--height" && i + 1 < argc) {
                height = std::stoi(argv[++i]);
            } else if (argument == "--output" && i + 1 < argc) {
                output = argv[++i];
            } else if (argument == "--help") {
                std::cout << "Usage: sre-intel [--memory-report] [--width N] [--height N] [--output FILE]\n";
                return 0;
            } else {
                std::cerr << "Unknown or incomplete argument: " << argument << '\n';
                return 2;
            }
        }

        if (memory_report) {
            sre::SystemMemorySnapshot snapshot{};
            std::string error;
            if (!sre::query_system_memory(snapshot, error)) {
                std::cerr << "Memory query failed: " << error << '\n';
                return 3;
            }

            const auto budget = sre::calculate_memory_budget(snapshot);
            constexpr double bytes_per_gib =
                1024.0 * 1024.0 * 1024.0;
            const auto gib = [bytes_per_gib](std::uint64_t bytes) {
                return static_cast<double>(bytes) / bytes_per_gib;
            };

            std::cout << std::fixed << std::setprecision(2)
                      << "SRE-INTEL system memory advisor\n"
                      << "Installed RAM: " << gib(snapshot.total_physical_bytes)
                      << " GiB\n"
                      << "Available now: " << gib(budget.available_bytes)
                      << " GiB\n"
                      << "System memory load: "
                      << snapshot.memory_load_percent << "%\n"
                      << "Safety reserve: "
                      << gib(budget.safety_reserve_bytes) << " GiB\n"
                      << "Suggested SRE-INTEL soft budget: "
                      << gib(budget.suggested_budget_bytes) << " GiB\n"
                      << "\nThis is a planning limit for allocations owned by "
                         "SRE-INTEL only.\n"
                      << "It does not free RAM or limit LARP-AMD / the game.\n";
            return 0;
        }

        std::size_t framebuffer_budget =
            std::numeric_limits<std::size_t>::max();
        sre::SystemMemorySnapshot current_memory{};
        std::string memory_error;
        if (sre::query_system_memory(current_memory, memory_error)) {
            const auto memory_plan =
                sre::calculate_memory_budget(current_memory);
            const auto max_size =
                static_cast<std::uint64_t>(
                    std::numeric_limits<std::size_t>::max());
            const auto planned = memory_plan.suggested_budget_bytes;
            framebuffer_budget = static_cast<std::size_t>(
                planned > max_size ? max_size : planned);
            std::cout << "SRE framebuffer allocation ceiling: "
                      << (static_cast<double>(framebuffer_budget) /
                          (1024.0 * 1024.0))
                      << " MiB (soft system-RAM plan)\n";
        } else {
            std::cerr << "Memory advisory unavailable: " << memory_error
                      << "; using the framebuffer's normal size checks.\n";
        }

        sre::Framebuffer framebuffer(width, height, framebuffer_budget);
        sre::CommandTranslator translator;
        sre::SoftwareCommandExecutor executor(framebuffer);
        constexpr auto origin = sre::CommandOrigin::Internal;

        if (!submit(translator, executor,
                    {origin, sre::ClearColor{{18, 22, 32}}})) {
            return 1;
        }

        // Back triangle first, then a smaller foreground triangle. The depth
        // buffer keeps the nearer surface visible regardless of draw order.
        if (!submit(translator, executor,
                    {origin, sre::DrawTriangle{
                        {width * 0.50f, height * 0.10f, 0.80f},
                        {width * 0.12f, height * 0.88f, 0.80f},
                        {width * 0.88f, height * 0.88f, 0.80f},
                        {55, 145, 210}}}) ||
            !submit(translator, executor,
                    {origin, sre::DrawTriangle{
                        {width * 0.50f, height * 0.28f, 0.20f},
                        {width * 0.34f, height * 0.62f, 0.20f},
                        {width * 0.66f, height * 0.62f, 0.20f},
                        {245, 180, 65}}})) {
            return 1;
        }

        if (!framebuffer.write_ppm(output)) {
            std::cerr << "Error: could not write output file: " << output << '\n';
            return 1;
        }

        const double memory_kib =
            static_cast<double>(framebuffer.memory_usage_bytes()) / 1024.0;
        std::cout << "SRE-INTEL software backend ready\n"
                  << "Resolution: " << width << 'x' << height << '\n'
                  << "Framebuffer + depth buffer: " << memory_kib << " KiB\n"
                  << "Output: " << output << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "Fatal error: " << error.what() << '\n';
        return 1;
    }
}
