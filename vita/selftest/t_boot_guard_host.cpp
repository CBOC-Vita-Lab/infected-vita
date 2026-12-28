// Host test of the crash-loop guard (app/src/app_boot_guard.cpp); each "start" of the app is a forked process.
//   g++ -O2 -std=c++17 -Wall -Wextra -Ivita/platform -Ivita/app/src vita/selftest/t_boot_guard_host.cpp -o /tmp/t_boot_guard && /tmp/t_boot_guard
#include "../app/src/app_boot_guard.cpp"

#include <stdarg.h>
#include <sys/wait.h>
#include <unistd.h>

// The three file calls and the log, on the current directory.
namespace plat {
void logf(const char*, ...) {}
bool file_exists(Root, const char* p) { return access(p, F_OK) == 0; }
bool file_remove(Root, const char* p) { return remove(p) == 0; }
bool file_write_all(Root, const char* p, const void* d, size_t n) {
    FILE* f = fopen(p, "wb");
    if (!f) return false;
    const bool ok = fwrite(d, 1, n, f) == n;
    return fclose(f) == 0 && ok;
}
bool file_read_all(Root, const char* p, void** d, size_t* n) {
    FILE* f = fopen(p, "rb");
    if (!f) return false;
    char* b = static_cast<char*>(malloc(256));
    *n = fread(b, 1, 256, f);
    *d = b;
    fclose(f);
    return true;
}
}  // namespace plat

static int bad = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); bad++; } } while (0)

enum End { kCrash, kCloseInCompile, kHealthy, kCrashAfterCompile };

// One start: returns whether it came up in safe mode.
static bool start(End end) {
    const pid_t pid = fork();
    if (pid == 0) {
        const bool safe = app::boot_guard_begin();
        if (end == kCloseInCompile) {
            app::boot_guard_slow_begin();
            app::boot_guard_slow_begin();
        } else if (end == kCrashAfterCompile) {
            app::boot_guard_slow_begin();
            app::boot_guard_slow_end();
            app::boot_guard_slow_end();
        } else if (end == kHealthy) {
            app::boot_guard_mark_healthy();
        }
        _exit(safe ? 1 : 0);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 1;
}

int main() {
    char dir[] = "/tmp/t_boot_guard_XXXXXX";
    if (!mkdtemp(dir) || chdir(dir) != 0) return 1;

    // A crash: the next start is safe; a healthy one clears it.
    CHECK(!start(kCrash));
    CHECK(start(kHealthy));
    CHECK(!start(kHealthy));

    // Closed twice during the first compile: no safe mode. A third time in a row: safe.
    CHECK(!start(kCloseInCompile));
    CHECK(!start(kCloseInCompile));
    CHECK(!start(kCloseInCompile));
    CHECK(start(kHealthy));
    CHECK(!start(kHealthy));

    // Closed during the compile, then a real crash after it: safe as for any crash.
    CHECK(!start(kCloseInCompile));
    CHECK(!start(kCrashAfterCompile));
    CHECK(start(kHealthy));

    // The marker of 2.1 ("attempts=N" alone) still counts.
    CHECK(plat::file_write_all(plat::Root::Data, "boot_guard.txt", "attempts=1\n", 11));
    CHECK(start(kHealthy));

    remove("boot_guard.txt");
    rmdir(dir);
    printf(bad ? "t_boot_guard_host: %d FAILED\n" : "t_boot_guard_host: OK\n", bad);
    return bad ? 1 : 0;
}
