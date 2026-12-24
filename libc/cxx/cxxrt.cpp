// The C++ runtime's last pieces, for programs on musl (libc/)
//
// C++ on ThreadOS is the host compiler's own libstdc++: its headers,
// and its static library for the few things that are not templates
// (the red-black tree behind std::map, the list node, RTTI for
// dynamic_cast). That library was built for glibc and with exceptions,
// and assumes a few things this system does not have - those are here,
// together with what is better taken from here than from it (operator
// new and std::string, below, whose library copies drag the exception
// runtime in).
//
// It is built twice. Most programs are built with -fno-exceptions,
// and wherever the library would throw (std::__throw_*, below), it
// says what went wrong and ends the program instead; the unwinder and
// its personality routine are never needed, and the stubs below only
// satisfy the library members that were compiled with exceptions on,
// ending the program if anything ever does reach them. A program that
// throws and catches - OpenAL Soft reports every error so, the tests
// of C++ itself - is linked with cxxrt-eh.o, built with
// THREADOS_CXX_EXCEPTIONS: none of those, the library's own throwing
// __throw_* and personality routine, and GCC's unwinder (libgcc_eh),
// which finds its way up the stack through the tables libc/libceh.ld
// keeps and _dl_find_object (libc/overlay/src/ldso) points it at.

#include <cctype>
#include <cerrno>
#include <cstdarg>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <new>
#include <string>
#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/random.h>
#include <sys/stat.h>

[[noreturn]] static void die(const char *what, const char *detail)
{
    std::fflush(stdout);
    std::fprintf(stderr, "C++: %s%s%s - ending the program\n", what,
                 detail ? ": " : "", detail ? detail : "");
    std::abort();
}

#ifndef THREADOS_CXX_EXCEPTIONS
namespace std {
[[noreturn]] void __throw_bad_alloc() { die("out of memory", 0); }
[[noreturn]] void __throw_bad_array_new_length() { die("bad array length", 0); }
[[noreturn]] void __throw_bad_cast() { die("bad cast", 0); }
[[noreturn]] void __throw_bad_typeid() { die("bad typeid", 0); }
[[noreturn]] void __throw_bad_exception() { die("bad exception", 0); }
[[noreturn]] void __throw_bad_function_call() { die("empty std::function called", 0); }
[[noreturn]] void __throw_logic_error(const char *s) { die("logic error", s); }
[[noreturn]] void __throw_domain_error(const char *s) { die("domain error", s); }
[[noreturn]] void __throw_invalid_argument(const char *s) { die("invalid argument", s); }
[[noreturn]] void __throw_length_error(const char *s) { die("length error", s); }
[[noreturn]] void __throw_out_of_range(const char *s) { die("out of range", s); }
[[noreturn]] void __throw_out_of_range_fmt(const char *s, ...) { die("out of range", s); }
[[noreturn]] void __throw_runtime_error(const char *s) { die("runtime error", s); }
[[noreturn]] void __throw_range_error(const char *s) { die("range error", s); }
[[noreturn]] void __throw_overflow_error(const char *s) { die("overflow", s); }
[[noreturn]] void __throw_underflow_error(const char *s) { die("underflow", s); }
[[noreturn]] void __throw_system_error(int e) { die("system error", std::strerror(e)); }
[[noreturn]] void __throw_bad_variant_access(const char *s) { die("bad variant access", s); }
[[noreturn]] void __throw_bad_variant_access(bool) { die("bad variant access", 0); }
}
#endif

// operator new and delete, on malloc. The library's own versions would
// do as well, but the nothrow ones are built with exceptions on and
// drag the unwinder in behind them; these are the whole family, so the
// linker never reaches for the library's.
void *operator new(std::size_t n)
{
    void *p = std::malloc(n ? n : 1);
    if (!p)
        std::__throw_bad_alloc();
    return p;
}
void *operator new[](std::size_t n) { return operator new(n); }
void *operator new(std::size_t n, const std::nothrow_t &) noexcept
{
    return std::malloc(n ? n : 1);
}
void *operator new[](std::size_t n, const std::nothrow_t &) noexcept
{
    return std::malloc(n ? n : 1);
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete[](void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t) noexcept { std::free(p); }
void operator delete(void *p, const std::nothrow_t &) noexcept { std::free(p); }
void operator delete[](void *p, const std::nothrow_t &) noexcept { std::free(p); }

// The over-aligned ones (C++17), for types aligned past what malloc
// gives - OpenAL Soft's mixer state, for one. The library's would
// bring its own std::nothrow, a second one beside the one below.
void *operator new(std::size_t n, std::align_val_t a)
{
    std::size_t al = static_cast<std::size_t>(a);
    void *p = std::aligned_alloc(al, (n + al - 1) / al * al ?: al);
    if (!p)
        std::__throw_bad_alloc();
    return p;
}
void *operator new[](std::size_t n, std::align_val_t a) { return operator new(n, a); }
void *operator new(std::size_t n, std::align_val_t a, const std::nothrow_t &) noexcept
{
    std::size_t al = static_cast<std::size_t>(a);
    return std::aligned_alloc(al, (n + al - 1) / al * al ?: al);
}
void *operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t &t) noexcept
{
    return operator new(n, a, t);
}
void operator delete(void *p, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void *p, std::align_val_t) noexcept { std::free(p); }
void operator delete(void *p, std::size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete[](void *p, std::size_t, std::align_val_t) noexcept { std::free(p); }
void operator delete(void *p, std::align_val_t, const std::nothrow_t &) noexcept { std::free(p); }
void operator delete[](void *p, std::align_val_t, const std::nothrow_t &) noexcept { std::free(p); }

namespace std {
const nothrow_t nothrow{};

// std::string, instantiated here rather than taken from the library.
// The library's copy (string-inst.o) was compiled with exceptions, so
// its members catch and rethrow - and linking it pulls in the whole
// exception runtime and the unwinder after it. Instantiated in this
// file, which is built with -fno-exceptions, the same members end the
// program through __throw_* instead, and the library's is never
// needed.
template class __cxx11::basic_string<char>;
}

extern "C" {

// glibc 2.32's "is this process single-threaded", which libstdc++ reads
// to decide whether its reference counts need atomic instructions. musl
// has no such flag, and programs on it do start threads (pthreads,
// libc/overlay/src/thread/x86_64/clone.s), so the answer is always no:
// counts shared between threads must not be torn
char __libc_single_threaded = 0;

void *__dso_handle = &__dso_handle;

[[noreturn]] void __cxa_pure_virtual() { die("pure virtual function called", 0); }
[[noreturn]] void __cxa_deleted_virtual() { die("deleted virtual function called", 0); }

#ifndef THREADOS_CXX_EXCEPTIONS
// Never reached: nothing throws (see above). The library's exception
// code names the rest of the unwinder too.
[[noreturn]] void _Unwind_Resume(void *) { die("unwinding", 0); }
[[noreturn]] int _Unwind_RaiseException(void *) { die("unwinding", 0); }
[[noreturn]] int _Unwind_Resume_or_Rethrow(void *) { die("unwinding", 0); }
void _Unwind_DeleteException(void *) {}
unsigned long _Unwind_GetRegionStart(void *) { return 0; }
unsigned long _Unwind_GetTextRelBase(void *) { return 0; }
unsigned long _Unwind_GetDataRelBase(void *) { return 0; }
int __gxx_personality_v0(int, int, unsigned long, void *, void *)
{
    die("unwinding", 0);
}
// The library's locale and stream members name it (a throw that breaks
// a dynamic exception specification). Without it here the linker takes
// the library's personality routine, whose member asks for the
// unwinder's register calls - a program linked with --gc-sections drops
// those again, java (linked whole, for dlsym) cannot.
[[noreturn]] void __cxa_call_unexpected(void *) { die("unwinding", 0); }
#endif

// glibc's strerror_r, which returns the message, where musl's - the
// standard's - returns a number and only fills the buffer. The library
// asks for glibc's (std::error_code::message, a system_error's what());
// the Makefile renames the one name it calls in its copy of the
// library to this one.
char *__gnu_strerror_r(int e, char *buf, size_t n)
{
    if (strerror_r(e, buf, n) != 0 && n)
        buf[0] = 0;
    return buf;
}

#ifdef __SIZEOF_FLOAT128__
// glibc's strfromf128: the library's std::to_chars for _Float128 calls
// it, in the member that holds to_chars for float and double as well,
// so a program printing a float with to_chars (OpenAL Soft) links it
// in - and java, linked whole for dlsym, cannot leave it out. musl's
// printf knows no quad precision, so the value is printed as a long
// double: to its 64 bits of mantissa, not the quad's 113, which only a
// _Float128 printed to more than 19 digits would show.
int strfromf128(char *str, size_t n, const char *format, __float128 f)
{
    // strfrom*'s format is "%[.precision]conversion"; long double's is
    // the same with an L before the conversion
    char fmt[32];
    size_t len = std::strlen(format);
    if (len < 2 || len > sizeof fmt - 2) {
        if (n)
            str[0] = 0;
        return 0;
    }
    std::memcpy(fmt, format, len - 1);
    fmt[len - 1] = 'L';
    fmt[len] = format[len - 1];
    fmt[len + 1] = 0;
    return std::snprintf(str, n, fmt, (long double)f);
}
#endif

// glibc's checked and renamed variants, referenced by the library's
// members built with _FORTIFY_SOURCE or for C23
int __sprintf_chk(char *s, int, size_t, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = std::vsprintf(s, fmt, ap);
    va_end(ap);
    return n;
}
ssize_t __read_chk(int fd, void *buf, size_t n, size_t)
{
    return read(fd, buf, n);
}
int __fprintf_chk(FILE *f, int, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = std::vfprintf(f, fmt, ap);
    va_end(ap);
    return n;
}
void *__memcpy_chk(void *d, const void *s, size_t n, size_t)
{
    return std::memcpy(d, s, n);
}
void *__memmove_chk(void *d, const void *s, size_t n, size_t)
{
    return std::memmove(d, s, n);
}
void *__memset_chk(void *d, int c, size_t n, size_t)
{
    return std::memset(d, c, n);
}
wchar_t *__wmemset_chk(wchar_t *d, wchar_t c, size_t n, size_t)
{
    return std::wmemset(d, c, n);
}
wchar_t *__wmemcpy_chk(wchar_t *d, const wchar_t *s, size_t n, size_t)
{
    return std::wmemcpy(d, s, n);
}
size_t __mbsrtowcs_chk(wchar_t *d, const char **s, size_t n, mbstate_t *ps,
                       size_t)
{
    return std::mbsrtowcs(d, s, n, ps);
}
size_t __mbsnrtowcs_chk(wchar_t *d, const char **s, size_t nms, size_t n,
                        mbstate_t *ps, size_t)
{
    return mbsnrtowcs(d, s, nms, n, ps);
}
// The large-file names: off_t is 64 bits here already (std::fstream's
// members call the descriptor ones, and std::filebuf opens with
// fopen64 - clang's driver opens files through it)
FILE *fopen64(const char *path, const char *mode) { return fopen(path, mode); }
off_t ftello64(FILE *f) { return ftello(f); }
int fseeko64(FILE *f, off_t off, int whence) { return fseeko(f, off, whence); }
off_t lseek64(int fd, off_t off, int whence) { return lseek(fd, off, whence); }
int fstat64(int fd, struct stat *st) { return fstat(fd, st); }
// openat checked for a missing mode: std::filesystem's directory
// iterators open with it, never with O_CREAT
int __openat_2(int dir, const char *path, int flags)
{
    return openat(dir, path, flags);
}
unsigned long __isoc23_strtoul(const char *s, char **end, int base)
{
    return std::strtoul(s, end, base);
}
unsigned int arc4random(void)
{
    unsigned int v = 0;
    getrandom(&v, sizeof(v), 0);
    return v;
}

}

// Destructors of thread_local objects (WebKit has many). libstdc++ hands
// them to glibc's __cxa_thread_atexit_impl, which runs them when the
// thread ends; musl has none. Here each thread keeps a list, newest
// first so that they run in the reverse of the order they were made, in
// a pthread key whose destructor runs it when the thread ends.
namespace {
struct thread_dtor {
    void (*fn)(void *);
    void *obj;
    thread_dtor *next;
};
pthread_key_t dtor_key;
pthread_once_t dtor_once = PTHREAD_ONCE_INIT;

void run_thread_dtors(void *p)
{
    for (auto *d = static_cast<thread_dtor *>(p); d;) {
        auto *next = d->next;
        d->fn(d->obj);
        std::free(d);
        d = next;
    }
}

void make_dtor_key() { pthread_key_create(&dtor_key, run_thread_dtors); }
}

extern "C" int __cxa_thread_atexit_impl(void (*fn)(void *), void *obj, void *)
{
    pthread_once(&dtor_once, make_dtor_key);
    auto *d = static_cast<thread_dtor *>(std::malloc(sizeof(thread_dtor)));
    if (!d)
        return -1;
    d->fn = fn;
    d->obj = obj;
    d->next = static_cast<thread_dtor *>(pthread_getspecific(dtor_key));
    pthread_setspecific(dtor_key, d);
    return 0;
}

// The C locale, in glibc's shape. libstdc++ was built for glibc, whose
// locale_t points at a structure that carries the character tables
// after its categories: ctype<char> takes the table it classifies by,
// and those of toupper and tolower, from there (the library's
// config/os/gnu-linux/ctype_configure_char.cc) - and a stream looks up
// every character it skips or parses in them. musl's locale_t is its
// six categories alone, so the library read whatever lay past them,
// and a program that read a number from a stream (Luanti, every
// setting) took a fault. The Makefile renames the library's calls that
// make, copy and free a locale (all of them in c++locale.o) to these,
// which give it glibc's shape: musl's categories first - the library
// hands the locale to musl's uselocale, strtod_l and nl_langinfo_l,
// which read only those - then the tables, the C locale's: musl has no
// other single-byte one.
namespace {
constexpr int MUSL_CATEGORIES = 6;   // musl's struct __locale_struct

struct glibc_locale {
    const void *categories[13];      // glibc's __locales; musl's six first
    const unsigned short *ctype_b;
    const int *ctype_tolower;
    const int *ctype_toupper;
    const char *names[13];
};
static_assert(offsetof(glibc_locale, ctype_b) == 13 * sizeof(void *),
              "glibc's tables follow its thirteen categories");

// glibc's tables run from -128 (a signed char) to 255; the locale
// points at 0 in them
unsigned short class_table[384];
int lower_table[384], upper_table[384];
pthread_once_t tables_once = PTHREAD_ONCE_INIT;

void make_tables()
{
    for (int i = 0; i < 384; i++) {
        int c = i - 128, u = c & 0xff, m = 0;
        if (u < 128) {   // the C locale has classes for ASCII alone
            m = (isupper(u) ? _ISupper : 0) | (islower(u) ? _ISlower : 0) |
                (isalpha(u) ? _ISalpha : 0) | (isdigit(u) ? _ISdigit : 0) |
                (isxdigit(u) ? _ISxdigit : 0) | (isspace(u) ? _ISspace : 0) |
                (isprint(u) ? _ISprint : 0) | (isgraph(u) ? _ISgraph : 0) |
                (isblank(u) ? _ISblank : 0) | (iscntrl(u) ? _IScntrl : 0) |
                (ispunct(u) ? _ISpunct : 0) | (isalnum(u) ? _ISalnum : 0);
        }
        class_table[i] = static_cast<unsigned short>(m);
        lower_table[i] = u < 128 ? tolower(u) : c;
        upper_table[i] = u < 128 ? toupper(u) : c;
    }
}
}

extern "C" locale_t __gnu_newlocale(int mask, const char *name, locale_t base)
{
    pthread_once(&tables_once, make_tables);
    // glibc reads 1 << LC_ALL as every category, musl LC_ALL_MASK
    if (mask & (1 << LC_ALL))
        mask = (mask & ~(1 << LC_ALL)) | LC_ALL_MASK;
    // musl changes in place a locale it did not make itself: given a
    // copy of the base's categories, it changes and returns the copy
    const void *cats[MUSL_CATEGORIES] = {};
    auto *g = reinterpret_cast<glibc_locale *>(base);
    if (g)
        std::memcpy(cats, g->categories, sizeof cats);
    locale_t made = newlocale(mask, name,
                              g ? reinterpret_cast<locale_t>(cats) : nullptr);
    if (!made)
        return nullptr;   // errno says why, as glibc's would
    if (!g)
        g = static_cast<glibc_locale *>(std::calloc(1, sizeof(glibc_locale)));
    if (g) {
        std::memcpy(g->categories, made, sizeof cats);
        g->ctype_b = class_table + 128;
        g->ctype_tolower = lower_table + 128;
        g->ctype_toupper = upper_table + 128;
        for (auto &n : g->names)
            n = "C";
    }
    // musl's own copy, if it made one, is in g now (its builtin locales
    // are never freed)
    if (made != reinterpret_cast<locale_t>(cats))
        freelocale(made);
    if (!g)
        errno = ENOMEM;
    return reinterpret_cast<locale_t>(g);
}

extern "C" locale_t __gnu_duplocale(locale_t l)
{
    auto *g = static_cast<glibc_locale *>(std::malloc(sizeof(glibc_locale)));
    if (g)
        *g = *reinterpret_cast<glibc_locale *>(l);
    return reinterpret_cast<locale_t>(g);
}

extern "C" void __gnu_freelocale(locale_t l)
{
    std::free(l);
}
