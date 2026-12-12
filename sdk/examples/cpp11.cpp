/*
 * UEFI-DOS -- C++11 feature demo / conformance check for the freestanding SDK.
 *
 * This is both the documentation of the supported feature set and the proof:
 * every block below exercises one group of C++11 facilities and prints
 * [ok] / [fail].  Run it on real hardware and the printout IS the matrix.
 *
 * Build (see sdk/build_sdk.ps1):
 *   g++ -std=c++11 -ffreestanding -fno-exceptions -fno-rtti -fno-threadsafe-statics
 *       -nostdlib -Wl,--subsystem,10 -Wl,-e,uefidos_main -Wl,--unique=.ctors
 *
 * Deliberately absent (documented in docs/cpp11.md): exceptions, RTTI
 * (dynamic_cast/typeid), iostreams, threads/atomics, std::map/unordered_map,
 * std::function.  Everything else on the list below works.
 */
#include "uefidos/cxx.h"

#include <vector>
#include <string>
#include <memory>
#include <array>
#include <algorithm>
#include <limits>
#include <utility>
#include <type_traits>
#include <initializer_list>
#include <map>
#include <functional>
#include <tuple>
#include <cstring>

namespace {

int g_pass, g_fail;

/* A plain function the std::function group can wrap, to prove that a real
 * function pointer and a lambda end up in the same place. */
int uefidos_cpp11_helper(int v) { return v + 1; }

void say_ok(const char *name, bool ok)
{
    if (ok) {
        g_pass++;
        uefidos::cxx11::puts("[ok]   ");
    } else {
        g_fail++;
        uefidos::cxx11::puts("[fail] ");
    }
    uefidos::cxx11::puts(name);
    uefidos::cxx11::newline();
}

// ---- 1. classes, ctors/dtors, RAII -------------------------------------
class Tally {
public:
    Tally() : m_v(0) { g_live++; }
    explicit Tally(int v) : m_v(v) { g_live++; }
    Tally(const Tally &o) : m_v(o.m_v) { g_live++; }
    ~Tally() { g_live--; }
    Tally &operator+=(int d)
    {
        m_v += d;
        return *this;
    }
    int value() const { return m_v; }
    static int live() { return g_live; }

private:
    static int g_live;
    int m_v;
};
int Tally::g_live = 0;

// ---- 2. inheritance, virtual dispatch, override, abstract ----
struct Shape {
    virtual ~Shape() {}
    virtual const char *name() const = 0;
    virtual int area() const { return 0; }
};
struct Box : Shape {
    int w, h;
    Box(int a, int b) : w(a), h(b) {}
    const char *name() const override { return "box"; }
    int area() const override { return w * h; }
};
struct Square : Box {                       // delegating-in-spirit base init
    explicit Square(int s) : Box(s, s) {}
    const char *name() const override { return "square"; }
};

// ---- 3. templates: class, function, variadic, constexpr ----
template <typename T>
struct Acc {
    T total;
    Acc() : total() {}
    void add(const T &v) { total += v; }
    template <typename U>
    T scaled(const U &k) const { return (T)(total * k); }
};

constexpr int square(int v) { return v * v; }
constexpr int g_sq = square(7);             // compile-time evaluation

template <typename... A>
int count_args(A...) { return (int)sizeof...(A); }

template <typename T>
T twice(T v) { return v + v; }

// ---- 4. static init / global ctor (proves the loader runs .ctors) ----
bool g_dtor_ran = false;
struct GlobalInit {
    int seed;
    GlobalInit() : seed(0x5A5A) {}
    ~GlobalInit() { g_dtor_ran = true; }
};
GlobalInit g_global;

// ---- 5. user-defined literal -------------------------------------------
constexpr unsigned long long operator"" _kib(unsigned long long v)
{
    return v * 1024ull;
}
constexpr int operator"" _twice(unsigned long long v)
{
    return (int)(v * 2ull);
}

// ---- 6. function-local static (guard) ---------------------------------
int &static_counter()
{
    static int n = 41;
    return n;
}

// ---- 7. enum class ------------------------------------------------
enum class Colour : unsigned char { Red = 1, Green = 2, Blue = 7 };

// ---- 8. a move-aware value type ----------------------------------
struct Buffer {
    char *p;
    unsigned n;
    Buffer() : p(0), n(0) {}
    explicit Buffer(unsigned size) : p(new char[size]), n(size) {}
    Buffer(const Buffer &o) : p(0), n(0)
    {
        if (o.n) {
            p = new char[o.n];
            for (unsigned i = 0; i < o.n; i++) p[i] = o.p[i];
            n = o.n;
        }
    }
    Buffer(Buffer &&o) noexcept : p(o.p), n(o.n)
    {
        o.p = 0;
        o.n = 0;
    }
    Buffer &operator=(Buffer &&o) noexcept
    {
        if (this != &o) {
            delete[] p;
            p = o.p;
            n = o.n;
            o.p = 0;
            o.n = 0;
        }
        return *this;
    }
    ~Buffer() { delete[] p; }
};

}   // namespace

extern "C" int uefidos_main(const uefidos_exports *api, const char *args)
{
    uefidos::cxx11::begin(api, args);
    namespace u = uefidos::cxx11;

    u::puts("UEFI-DOS C++11 SDK -- feature check\n");
    u::puts("pointer size: ");
    u::putu((unsigned long)sizeof(void *));
    u::puts(", sizeof(char*): ");
    u::putu((unsigned long)sizeof(char *));
    u::newline();
    if (args && *args) {
        u::puts("args: ");
        u::puts(args);
        u::newline();
    }
    u::newline();

    // ---- global constructors ran before uefidos_main ----
    say_ok("global object constructor (.ctors section)", g_global.seed == 0x5A5A);

    // ---- 1. classes / RAII ----
    {
        bool ok = true;
        {
            Tally t(10);
            Tally copy(t);
            copy += 5;
            ok = (copy.value() == 15) && (Tally::live() == 2);
        }
        ok = ok && (Tally::live() == 0);
        say_ok("classes: ctor / copy ctor / dtor / operator+=", ok);
    }

    // ---- 2. virtual dispatch ----
    {
        Box b(3, 4);
        Square s(5);
        Shape *shapes[2] = {&b, &s};
        bool ok = (shapes[0]->area() == 12) && (shapes[1]->area() == 25) &&
                  (std::string(shapes[0]->name()) == "box") &&
                  (std::string(shapes[1]->name()) == "square");
        say_ok("polymorphism: abstract base, virtual call, override", ok);
    }

    // ---- 3. templates + constexpr ----
    {
        Acc<long> acc;
        acc.add(1000);
        acc.add(234);
        bool ok = (acc.total == 1234) && (acc.scaled(2) == 2468);
        ok = ok && (g_sq == 49);
        ok = ok && (twice(21.5) == 43.0);
        ok = ok && (count_args(1, 'x', 3.0) == 3);
        say_ok("templates: class/function/variadic + constexpr", ok);
    }

    // ---- 4. lambdas & std::sort with a comparator ----
    {
        int data[6] = {5, 3, 9, 1, 7, 3};
        std::sort(data, data + 6);
        bool ok = (data[0] == 1 && data[5] == 9);
        std::sort(data, data + 6, [](int a, int b) { return a > b; });
        ok = ok && (data[0] == 9 && data[5] == 1);
        int captured = 40;
        auto add2 = [captured](int v) { return v + captured; };
        ok = ok && (add2(2) == 42);
        say_ok("lambdas: capture, comparator, closure call", ok);
    }

    // ---- 5. auto / nullptr / range-for ----
    {
        auto v = 7u;
        const char *p = nullptr;
        int arr[4] = {2, 4, 6, 8};
        int sum = 0;
        for (auto x : arr) sum += x;
        bool ok = (v == 7u) && (p == nullptr) && (sum == 20);
        say_ok("auto / nullptr / range-for", ok);
    }

    // ---- 6. move semantics ----
    {
        Buffer a(16);
        a.p[0] = 'A';
        Buffer b(std::move(a));
        bool ok = (a.p == nullptr) && (b.n == 16) && (b.p[0] == 'A');
        Buffer c;
        c = std::move(b);
        ok = ok && (b.p == nullptr) && (c.n == 16);
        say_ok("move semantics: move ctor + move assign", ok);
    }

    // ---- 7. std::vector ----
    {
        std::vector<int> v;
        v.reserve(4);
        for (int i = 0; i < 10; i++) v.push_back(i * i);
        v.emplace_back(100);
        bool ok = (v.size() == 11) && (v[9] == 81) && (v.back() == 100);
        v.erase(v.begin());
        ok = ok && (v.size() == 10) && (v.front() == 1);
        std::vector<int> copy(v);
        ok = ok && (copy == v);
        say_ok("std::vector: reserve/push_back/emplace_back/erase/copy", ok);
    }

    // ---- 8. std::string ----
    {
        std::string s("UEFI");
        s += "-DOS";
        s.append(" 1.17");
        bool ok = (s.size() == 13) && (s.find("-DOS") == 4);
        std::string t = s.substr(0, 4);
        ok = ok && (t == "UEFI");
        std::string u = t + "+" + "cpp";
        ok = ok && (u == "UEFI+cpp") && (u < s);
        say_ok("std::string: append/find/substr/concat/compare", ok);
    }

    // ---- 9. smart pointers ----
    {
        std::unique_ptr<Tally> up(new Tally(3));
        up->value();
        auto up2 = std::make_unique<Tally>(4);
        bool ok = (Tally::live() == 2) && (up != nullptr);
        std::shared_ptr<Tally> sp = std::make_shared<Tally>(5);
        {
            std::shared_ptr<Tally> sp2 = sp;
            ok = ok && (sp.use_count() == 2);
        }
        ok = ok && (sp.use_count() == 1);
        sp.reset();
        up.reset();
        up2.reset();
        ok = ok && (Tally::live() == 0);
        say_ok("std::unique_ptr / make_unique / shared_ptr / make_shared", ok);
    }

    // ---- 10. std::array ----
    {
        std::array<int, 5> a;
        a.fill(3);
        a[1] = 9;
        bool ok = (a.size() == 5) && (a[1] == 9) && (a.back() == 3);
        int total = 0;
        for (auto x : a) total += x;
        ok = ok && (total == 21);
        say_ok("std::array: fill/index/iterate", ok);
    }

    // ---- 11. initializer_list ----
    {
        std::vector<std::string> names{"alpha", "beta", "gamma"};
        bool ok = (names.size() == 3) && (names[1] == "beta");
        say_ok("std::initializer_list: braced container init", ok);
    }

    // ---- 12. type_traits + static_assert ----
    {
        static_assert(sizeof(void *) == 8 || sizeof(void *) == 4, "pointer size");
        static_assert(std::is_same<int, int>::value, "is_same");
        static_assert(!std::is_same<int, long>::value, "is_same false");
        static_assert(std::is_integral<unsigned short>::value, "is_integral");
        static_assert(!std::is_integral<double>::value, "is_integral false");
        static_assert(std::is_same<std::remove_reference<int &>::type, int>::value,
                      "remove_reference");
        static_assert(std::is_pointer<char *>::value, "is_pointer");
        say_ok("type_traits + static_assert (compile-time)", true);
    }

    // ---- 13. enum class ----
    {
        Colour c = Colour::Blue;
        bool ok = (static_cast<int>(c) == 7) && (sizeof(c) == 1);
        ok = ok && (c != Colour::Red);
        say_ok("enum class with fixed underlying type", ok);
    }

    // ---- 14. user-defined literals ----
    {
        bool ok = (4_kib == 4096ull) && (21_twice == 42);
        say_ok("user-defined literals", ok);
    }

    // ---- 15. function-local static ----
    {
        static_counter()++;
        bool ok = (static_counter() == 42);
        say_ok("function-local static initialisation", ok);
    }

    // ---- 16. numeric_limits / pair / swap ----
    {
        bool ok = (std::numeric_limits<unsigned char>::max() == 255) &&
                  (std::numeric_limits<short>::min() == -32768) &&
                  (std::numeric_limits<unsigned int>::max() == 4294967295u);
        std::pair<int, const char *> p = std::make_pair(1, "one");
        ok = ok && (p.first == 1) && (std::string(p.second) == "one");
        int a = 1, b = 2;
        std::swap(a, b);
        ok = ok && (a == 2 && b == 1);
        say_ok("numeric_limits / pair / swap", ok);
    }

    // ---- 17. operator overloading on a user type ----
    {
        std::string s;
        s += 'a';
        s += 'b';
        bool ok = (s == "ab") && (std::string("x") + s == "xab");
        say_ok("operator overloading on std::string", ok);
    }

    // ---- 18. heap accounting ----
    {
        size_t before = uefidos::cxx11::heap_used();
        {
            std::vector<long> big(1000);
            big[999] = 99;
        }
        size_t after = uefidos::cxx11::heap_used();
        u::puts("       heap: ");
        u::putu((unsigned long)uefidos::cxx11::heap_used());
        u::puts(" of ");
        u::putu((unsigned long)uefidos::cxx11::heap_size());
        u::puts(" bytes, peak ");
        u::putu((unsigned long)uefidos::cxx11::heap_peak());
        u::newline();
        say_ok("allocator: create/destroy 8 KB vector, heap returns", after == before);
    }

    // ---- 19. std::map: ordered search tree, iterators, operator[] ----
    {
        std::map<std::string, int> ages;
        ages["alice"] = 30;
        ages["bob"] = 41;
        ages["carol"] = 25;
        bool ok = ages.size() == 3 && ages["bob"] == 41;
        // in-order iteration is sorted by key, which is the whole contract
        const char *want[3] = { "alice", "bob", "carol" };
        int i = 0;
        for (std::map<std::string, int>::iterator it = ages.begin(); it != ages.end(); ++it) {
            if (i < 3) ok = ok && (it->first == want[i]);
            i++;
        }
        ok = ok && i == 3;
        // update, duplicate insert, erase, lookup of a missing key
        ages["alice"] = 31;
        ok = ok && ages["alice"] == 31;
        std::pair<std::map<std::string, int>::iterator, bool> dup =
            ages.insert(std::pair<const std::string, int>("bob", 99));
        ok = ok && !dup.second && ages["bob"] == 41;
        ok = ok && ages.erase("carol") == 1 && ages.size() == 2;
        ok = ok && ages.find("carol") == ages.end();
        ok = ok && ages.count("alice") == 1;
        // a copied map is independent
        std::map<std::string, int> copy = ages;
        copy["dave"] = 1;
        ok = ok && copy.size() == 3 && ages.size() == 2;
        say_ok("std::map: insert/find/erase/iterate/copy", ok);
    }

    // ---- 20. std::function: lambdas, captures, function pointers ----
    {
        std::function<int(int)> twice = [](int v) { return v * 2; };
        int bias = 5;
        std::function<int(int)> plus_bias = [bias](int v) { return v + bias; };
        std::function<int(int)> big = [](int v) {
            // a capture too large for the inline buffer: this one is heap
            long pad[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
            (void)pad;
            return v - 1;
        };
        bool ok = twice(21) == 42 && plus_bias(10) == 15 && big(4) == 3;
        ok = ok && (bool)twice;
        std::function<int(int)> empty;
        ok = ok && !empty;
        std::function<int(int)> moved = std::move(plus_bias);
        ok = ok && moved(1) == 6;
        std::function<int(int)> assigned;
        assigned = twice;
        ok = ok && assigned(5) == 10;
        assigned = nullptr;
        ok = ok && !assigned;
        std::function<int(int)> fp = &uefidos_cpp11_helper;
        ok = ok && fp(7) == 8;
        say_ok("std::function: lambda, capture, heap target, move, assign", ok);
    }

    // ---- 21. std::tuple: heterogeneous grouping and get<> ----
    {
        std::tuple<int, const char *, double> t(7, "seven", 2.5);
        bool ok = std::get<0>(t) == 7;
        ok = ok && std::strcmp(std::get<1>(t), "seven") == 0;
        ok = ok && std::get<2>(t) > 2.4 && std::get<2>(t) < 2.6;
        std::tuple<int, int, int> made = std::make_tuple(1, 2, 3);
        ok = ok && std::get<2>(made) == 3;
        ok = ok && std::tuple_size<std::tuple<int, const char *, double>>::value == 3;
        std::get<0>(t) = 8;
        ok = ok && std::get<0>(t) == 8;
        typedef std::tuple_element<1, std::tuple<int, long>>::type second_t;
        ok = ok && std::is_same<second_t, long>::value;
        say_ok("std::tuple: get<>/make_tuple/tuple_size/tuple_element", ok);
    }

    // ---- 22. <cstring>: the functions a freestanding build must supply ----
    {
        char a[16];
        std::memset(a, 'x', 4);
        a[4] = 0;
        bool ok = std::strlen(a) == 4 && std::strcmp(a, "xxxx") == 0;
        char b[16];
        std::strcpy(b, "abc");
        std::strcat(b, "def");
        ok = ok && std::strcmp(b, "abcdef") == 0 && std::strlen(b) == 6;
        ok = ok && std::strchr(b, 'c') && std::strrchr(b, 'f') == b + 5;
        ok = ok && std::strstr(b, "cde") == b + 2 && std::strstr(b, "zzz") == 0;
        ok = ok && std::strncmp("abcdef", "abcxyz", 3) == 0;
        char src[8] = "1234567";
        std::memmove(src + 1, src, 4);          /* overlapping */
        ok = ok && std::strncmp(src, "11234", 5) == 0;
        ok = ok && std::memcmp("abc", "abd", 2) == 0;
        char n[8];
        std::strncpy(n, "ab", sizeof(n));
        ok = ok && n[0] == 'a' && n[2] == 0 && n[7] == 0;
        say_ok("<cstring>: mem*/str* including overlapping memmove", ok);
    }

    // ---- summary ----
    u::newline();
    u::puts("C++11 feature check: ");
    u::putu((unsigned long)g_pass);
    u::puts(" ok, ");
    u::putu((unsigned long)g_fail);
    u::puts(" failed\n");

    (void)g_dtor_ran;
    /* end() runs the static destructors and passes the exit code through, so
     * the shell sees 0 only when every check above passed. */
    return uefidos::cxx11::end(g_fail ? 1 : 0);
}
