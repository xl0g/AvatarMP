#include <utils/safe_win32.h>

#include "checks.h"

#include "application.h"
#include "trace.h"

#include <cstdarg>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>

namespace AvatarMP::Core::Checks {
    namespace {
        struct Tally {
            uint32_t passes   = 0;
            uint32_t failures = 0;
            float worst       = -1.0f;
            std::string worstDetail;
        };
        std::mutex gMutex;
        std::map<std::string, Tally> gTallies; // ordered: lines come out sorted by name
        ULONGLONG gWindowStart     = 0;
        uint64_t gExceptionsBefore = 0;
        constexpr ULONGLONG kWindowMs = 5000;

        void WriteLine(FILE *file, const char *line) {
            SYSTEMTIME now;
            GetLocalTime(&now);
            if (file) {
                std::fprintf(file, "[%02u:%02u:%02u.%03u] %s\n", now.wHour, now.wMinute, now.wSecond, now.wMilliseconds, line);
            }
            Trace("check: %s", line);
        }
    } // namespace

    void Record(const char *name, bool pass, float badness, const char *detailFormat, ...) {
        std::lock_guard lock(gMutex);
        Tally &tally = gTallies[name];
        if (pass) {
            ++tally.passes;
            return;
        }
        ++tally.failures;
        if (badness > tally.worst) {
            char detail[256];
            va_list args;
            va_start(args, detailFormat);
            std::vsnprintf(detail, sizeof(detail), detailFormat, args);
            va_end(args);
            tally.worst       = badness;
            tally.worstDetail = detail;
        }
    }

    void Flush() {
        const ULONGLONG now = GetTickCount64();
        std::map<std::string, Tally> tallies;
        uint64_t exceptions = 0;
        {
            std::lock_guard lock(gMutex);
            if (!gWindowStart) {
                gWindowStart      = now;
                gExceptionsBefore = ExceptionsRaised();
                return;
            }
            if (now - gWindowStart < kWindowMs) {
                return;
            }
            gWindowStart = now;
            tallies.swap(gTallies);
            const uint64_t raised = ExceptionsRaised();
            exceptions            = raised - gExceptionsBefore;
            gExceptionsBefore     = raised;
        }
        FILE *file = std::fopen((gProjectPath + "\\checks.log").c_str(), "a");
        char line[512];
        // Exceptions are counted, not judged: the game raises a few by itself while loading.
        std::snprintf(line, sizeof(line), "exceptions %llu", static_cast<unsigned long long>(exceptions));
        WriteLine(file, line);
        for (const auto &[name, tally] : tallies) {
            if (tally.failures) {
                std::snprintf(line, sizeof(line), "%s PASS %u FAIL %u (worst: %s)", name.c_str(), tally.passes, tally.failures, tally.worstDetail.c_str());
            }
            else {
                std::snprintf(line, sizeof(line), "%s PASS %u", name.c_str(), tally.passes);
            }
            WriteLine(file, line);
        }
        if (file) {
            std::fclose(file);
        }
    }
} // namespace AvatarMP::Core::Checks
