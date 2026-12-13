// Leaks are not the bug class fuzzed here; keep ASan/UBSan on, LeakSanitizer off (SPEC 6.2 item 15).
extern "C" int __lsan_is_turned_off() { return 1; }
