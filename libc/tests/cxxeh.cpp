// cxxeh: C++ exceptions, thrown and caught (t_cxxeh)
//
// What a library that reports its errors by throwing - OpenAL Soft
// does - and the programs around it ask of the C++ runtime: a throw
// finds its handler by type, through the frames between, running
// their destructors; rethrown, nested, carried between threads in an
// exception_ptr; the standard library's own errors (at(), stoi, a
// failed allocation, a bad cast) catchable as the standard says; a
// stream that throws on a bad number - after the numbers before it,
// read through the character tables of the library's locale; many
// threads throwing at once. Every line it prints is the same as its
// build for the host prints there (t_cxxeh compares them).

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <ios>
#include <locale>
#include <limits>
#include <map>
#include <memory>
#include <new>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <typeinfo>
#include <variant>
#include <vector>

namespace {

int alive = 0;

struct Guard {
    int n;
    explicit Guard(int n) : n{n} { ++alive; }
    ~Guard() { --alive; }
};

struct Base : std::runtime_error {
    int code;
    Base(const char *s, int c) : std::runtime_error{s}, code{c} { }
};
struct Derived : Base {
    Derived(const char *s, int c) : Base{s, c} { }
};

[[gnu::noinline]] int deep(int n)
{
    Guard g{n};
    if(n == 0)
        throw Derived{"from the bottom", 1000};
    return deep(n - 1) + 1;
}

void plain()
{
    try {
        throw 42;
    } catch(int v) {
        std::printf("cxxeh: an int: %d\n", v);
    }
    try {
        throw std::string{"a string"};
    } catch(const std::string &s) {
        std::printf("cxxeh: a std::string: %s\n", s.c_str());
    }
    try {
        throw 2.5;
    } catch(int) {
        std::printf("cxxeh: wrong handler\n");
    } catch(double d) {
        std::printf("cxxeh: a double, past an int's handler: %g\n", d);
    }
}

void hierarchy()
{
    try {
        throw Derived{"derived", 7};
    } catch(const Base &b) {
        std::printf("cxxeh: caught as its base: %s, code %d, %s\n", b.what(), b.code,
            dynamic_cast<const Derived*>(&b) ? "still Derived" : "sliced");
    }
    try {
        throw Derived{"as std::exception", 8};
    } catch(const std::exception &e) {
        std::printf("cxxeh: caught as std::exception: %s\n", e.what());
    }
}

void unwinding()
{
    try {
        deep(1000);
    } catch(const Derived &d) {
        std::printf("cxxeh: through 1000 frames: %s, %d guards left\n", d.what(), alive);
    }
}

int seen = -1;
struct Watch {
    ~Watch() { seen = std::uncaught_exceptions(); }
};

void rethrow()
{
    try {
        Watch w;
        throw 1;
    } catch(int) {
        std::printf("cxxeh: a destructor the unwinding ran saw %d exception in flight\n",
            seen);
    }
    try {
        try {
            throw Derived{"rethrown", 3};
        } catch(const Base &) {
            std::printf("cxxeh: inner handler, rethrowing\n");
            throw;
        }
    } catch(const Derived &d) {
        std::printf("cxxeh: outer handler got the same object: %s\n", d.what());
    }
    try {
        try {
            throw std::logic_error{"first"};
        } catch(const std::exception &) {
            std::throw_with_nested(std::runtime_error{"second"});
        }
    } catch(const std::runtime_error &e) {
        std::printf("cxxeh: nested: %s", e.what());
        try {
            std::rethrow_if_nested(e);
        } catch(const std::logic_error &in) {
            std::printf(", inside it: %s\n", in.what());
        }
    }
}

void library()
{
    std::vector<int> v(3);
    try {
        (void)v.at(5);
    } catch(const std::out_of_range &) {
        std::printf("cxxeh: vector::at past the end: out_of_range\n");
    }
    std::string s{"abc"};
    try {
        (void)s.at(10);
    } catch(const std::out_of_range &) {
        std::printf("cxxeh: string::at past the end: out_of_range\n");
    }
    try {
        (void)std::stoi("not a number");
    } catch(const std::invalid_argument &) {
        std::printf("cxxeh: stoi of letters: invalid_argument\n");
    }
    try {
        (void)std::stoi("99999999999999999999");
    } catch(const std::out_of_range &) {
        std::printf("cxxeh: stoi of too many digits: out_of_range\n");
    }
    try {
        std::map<int, int> m;
        (void)m.at(1);
    } catch(const std::out_of_range &) {
        std::printf("cxxeh: map::at of a missing key: out_of_range\n");
    }
    try {
        volatile std::size_t huge = std::numeric_limits<std::size_t>::max() / 2;
        auto *p = new char[huge];
        std::printf("cxxeh: %p\n", static_cast<void*>(p));
    } catch(const std::bad_alloc &) {
        std::printf("cxxeh: new of half the address space: bad_alloc\n");
    }
    try {
        Base b{"b", 0};
        std::runtime_error &r = b;
        (void)dynamic_cast<std::logic_error&>(static_cast<std::exception&>(r));
    } catch(const std::bad_cast &) {
        std::printf("cxxeh: dynamic_cast of a reference: bad_cast\n");
    }
    try {
        std::variant<int, std::string> var{1};
        (void)std::get<std::string>(var);
    } catch(const std::bad_variant_access &) {
        std::printf("cxxeh: the wrong variant: bad_variant_access\n");
    }
    try {
        std::optional<int> o;
        (void)o.value();
    } catch(const std::bad_optional_access &) {
        std::printf("cxxeh: an empty optional: bad_optional_access\n");
    }
    try {
        std::function<void()> f;
        f();
    } catch(const std::bad_function_call &) {
        std::printf("cxxeh: an empty function: bad_function_call\n");
    }
}

// A message from the C library's table, through the one call of it
// that glibc and musl answer differently (cxxrt.cpp's __gnu_strerror_r)
void errors()
{
    std::error_code ec{ENOENT, std::generic_category()};
    std::printf("cxxeh: error_code(ENOENT): %s\n", ec.message().c_str());
    try {
        throw std::system_error{std::make_error_code(std::errc::permission_denied), "opening"};
    } catch(const std::runtime_error &e) {
        std::printf("cxxeh: system_error as runtime_error: %s\n", e.what());
    }
}

// Numbers and a word read from a stream, which skips the spaces
// between them by asking the locale's ctype<char> - the tables
// libstdc++ reads out of a locale, which on musl cxxrt.cpp's
// __gnu_newlocale makes - and characters classed and changed through
// the same tables; then a stream told to throw on a bad number, which
// does
void streams()
{
    std::istringstream in{"  42\t-17\n3.25 0x1F word  7"};
    int a = 0, b = 0, last = 0;
    double d = 0;
    unsigned x = 0;
    std::string w;
    in >> a >> b >> d >> std::hex >> x >> std::dec >> w >> last;
    std::printf("cxxeh: read from a stream: %d %d %.2f %u %s %d (%s)\n",
                a, b, d, x, w.c_str(), last, in ? "good" : "failed");
    const auto &ct = std::use_facet<std::ctype<char>>(std::locale::classic());
    std::string classes;
    for(char c : std::string{"aZ5 \t._~\x7f\xe9"}) {
        classes += ct.is(std::ctype_base::alpha, c) ? 'a' : '-';
        classes += ct.is(std::ctype_base::digit, c) ? 'd' : '-';
        classes += ct.is(std::ctype_base::space, c) ? 's' : '-';
        classes += ct.is(std::ctype_base::punct, c) ? 'p' : '-';
        classes += ct.is(std::ctype_base::upper, c) ? 'u' : '-';
        classes += ct.is(std::ctype_base::cntrl, c) ? 'c' : '-';
        classes += ct.is(std::ctype_base::print, c) ? 'r' : '-';
        classes += ' ';
    }
    std::printf("cxxeh: classes: %s\n", classes.c_str());
    std::string up{"Mixed Case 123"}, low{up};
    ct.toupper(&up[0], &up[0] + up.size());
    ct.tolower(&low[0], &low[0] + low.size());
    std::printf("cxxeh: toupper, tolower: %s, %s\n", up.c_str(), low.c_str());
    std::istringstream bad{"12 nope"};
    bad.exceptions(std::ios::failbit);
    int first = 0, second = -1;
    try {
        bad >> first >> second;
        std::printf("cxxeh: read %d %d from \"12 nope\"\n", first, second);
    } catch(const std::ios_base::failure &) {
        std::printf("cxxeh: a stream told to throw on a bad number: "
                    "ios_base::failure, after %d\n", first);
    } catch(const std::exception &) {
        std::printf("cxxeh: a stream told to throw on a bad number: "
                    "another exception, after %d\n", first);
    }
}

struct Made {
    std::unique_ptr<Guard> g;
    Made() try : g{std::make_unique<Guard>(1)} {
        throw std::runtime_error{"in the constructor"};
    } catch(const std::exception &e) {
        std::printf("cxxeh: constructor's try block: %s, %d guards left\n", e.what(), alive);
    }
};

void structure()
{
    try {
        Made m;
    } catch(const std::runtime_error &e) {
        std::printf("cxxeh: and out of it again: %s\n", e.what());
    }
    std::function<void(int)> f = [](int n) {
        if(n > 2)
            throw std::length_error{"from a lambda"};
    };
    try {
        for(int i = 0; i < 5; ++i)
            f(i);
    } catch(const std::length_error &e) {
        std::printf("cxxeh: through std::function: %s\n", e.what());
    }
    try {
        throw Guard{5};
    } catch(...) {
        auto p = std::current_exception();
        try {
            std::rethrow_exception(p);
        } catch(const Guard &g) {
            std::printf("cxxeh: catch(...) and rethrow_exception: a Guard of %d\n", g.n);
        }
    }
}

void threads()
{
    std::exception_ptr carried;
    std::thread t{[&carried] {
        try {
            throw Derived{"from another thread", 11};
        } catch(...) {
            carried = std::current_exception();
        }
    }};
    t.join();
    try {
        std::rethrow_exception(carried);
    } catch(const Derived &d) {
        std::printf("cxxeh: exception_ptr: %s, code %d\n", d.what(), d.code);
    }

    std::atomic<int> caught{0};
    std::vector<std::thread> many;
    for(int k = 0; k < 8; ++k)
        many.emplace_back([&caught, k] {
            for(int i = 0; i < 2000; ++i)
            {
                try {
                    if(i % 2)
                        throw Derived{"odd", i};
                    throw std::out_of_range{"even"};
                } catch(const Base &b) {
                    if(b.code == i)
                        caught.fetch_add(1);
                } catch(const std::out_of_range &) {
                    caught.fetch_add(1);
                }
            }
            (void)k;
        });
    for(auto &m : many)
        m.join();
    std::printf("cxxeh: 8 threads, 2000 throws each: %d caught\n", caught.load());
}

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    // What nothing catches ends the program, through std::terminate,
    // which says what it was
    if(argc > 1 && std::strcmp(argv[1], "uncaught") == 0) {
        std::printf("cxxeh: throwing what nobody catches\n");
        Guard g(1);
        throw std::runtime_error("nobody catches this");
    }
    plain();
    hierarchy();
    unwinding();
    rethrow();
    library();
    errors();
    streams();
    structure();
    threads();
    std::printf("cxxeh: %d guards alive at the end\n", alive);
    return 0;
}
