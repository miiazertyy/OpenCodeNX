// nxsh_bc.cpp — bc, as GNU bc 1.08 does it (Phase 6.1b). Numbers of any
// size with a scale, ibase and obase, functions with autos and array
// parameters (by value or by reference), if/else, while, for, break,
// continue, print, read(), the -l math library (s c a l e j), GNU's line
// wrapping at 70 columns (BC_LINE_LENGTH), -s and -w, and its messages.
//
// It is a port of GNU bc: the parser runs on the tables bison makes from
// bc.y, it compiles to the same byte code and runs it the same way, and the
// number routines are those of lib/number.c. So the results, the digits in
// other bases, the syntax-error recovery and even the "adr=" in a runtime
// error are the same as GNU's.
//
// dc is here too (at the end): GNU dc 1.4.1's evaluator, on the same numbers.
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "vfs.hpp"

namespace oc::nxsh {
namespace {

// ---------------------------------------------------------------------------
// Numbers (GNU bc's lib/number.c). A number is its sign, `len` digits before
// the point and `scale` after, most significant first.

struct Num {
    bool neg = false;
    int len = 1;
    int scale = 0;
    std::vector<unsigned char> d = std::vector<unsigned char>(1, 0);
};

Num new_num(int len, int scale) {
    Num n;
    n.len = len;
    n.scale = scale;
    n.d.assign((size_t)len + scale, 0);
    return n;
}

Num num_one() {
    Num n;
    n.d[0] = 1;
    return n;
}


void rm_leading_zeros(Num& n) {
    size_t k = 0;
    while (n.d[k] == 0 && n.len > 1) {
        k++;
        n.len--;
    }
    if (k) n.d.erase(n.d.begin(), n.d.begin() + k);
}

// Drops digits past `scale` (GNU just lowers n_scale).
void truncate_scale(Num& n, int scale) {
    if (scale < n.scale) {
        n.scale = scale;
        n.d.resize((size_t)n.len + scale);
    }
}

int do_compare(const Num& n1, const Num& n2, bool use_sign, bool ignore_last) {
    if (use_sign && n1.neg != n2.neg) return n1.neg ? -1 : 1;
    auto mag = [&](int m) { return (!use_sign || !n1.neg) ? m : -m; };
    if (n1.len != n2.len) return mag(n1.len > n2.len ? 1 : -1);
    int count = n1.len + std::min(n1.scale, n2.scale);
    size_t i = 0;
    while (count > 0 && n1.d[i] == n2.d[i]) {
        i++;
        count--;
    }
    if (ignore_last && count == 1 && n1.scale == n2.scale) return 0;
    if (count != 0) return mag(n1.d[i] > n2.d[i] ? 1 : -1);
    if (n1.scale != n2.scale) {
        if (n1.scale > n2.scale) {
            for (int k = n1.scale - n2.scale; k > 0; k--)
                if (n1.d[i++] != 0) return mag(1);
        } else {
            for (int k = n2.scale - n1.scale; k > 0; k--)
                if (n2.d[i++] != 0) return mag(-1);
        }
    }
    return 0;
}

int compare(const Num& a, const Num& b) { return do_compare(a, b, true, false); }

bool is_zero(const Num& n) {
    for (size_t i = 0, e = (size_t)n.len + n.scale; i < e; i++)
        if (n.d[i]) return false;
    return true;
}

// All but the last digit (at `scale`) zero, and that one 0 or 1.
bool is_near_zero(const Num& n, int scale) {
    if (scale > n.scale) scale = n.scale;
    int count = n.len + scale;
    size_t i = 0;
    while (count > 0 && n.d[i++] == 0) count--;
    return !(count != 0 && (count != 1 || n.d[i - 1] != 1));
}

Num do_add(const Num& n1, const Num& n2, int scale_min) {
    int sum_scale = std::max(n1.scale, n2.scale);
    int sum_digits = std::max(n1.len, n2.len) + 1;
    Num sum = new_num(sum_digits, std::max(sum_scale, scale_min));
    int n1bytes = n1.scale, n2bytes = n2.scale;
    long p1 = n1.len + n1bytes - 1, p2 = n2.len + n2bytes - 1;
    long ps = sum_scale + sum_digits - 1;
    if (n1bytes != n2bytes) {
        if (n1bytes > n2bytes)
            while (n1bytes > n2bytes) { sum.d[ps--] = n1.d[p1--]; n1bytes--; }
        else
            while (n2bytes > n1bytes) { sum.d[ps--] = n2.d[p2--]; n2bytes--; }
    }
    n1bytes += n1.len;
    n2bytes += n2.len;
    int carry = 0;
    while (n1bytes > 0 && n2bytes > 0) {
        int v = n1.d[p1--] + n2.d[p2--] + carry;
        if (v > 9) { carry = 1; v -= 10; } else carry = 0;
        sum.d[ps--] = (unsigned char)v;
        n1bytes--;
        n2bytes--;
    }
    const Num* rest = &n1;
    long pr = p1;
    if (n1bytes == 0) { n1bytes = n2bytes; rest = &n2; pr = p2; }
    while (n1bytes-- > 0) {
        int v = rest->d[pr--] + carry;
        if (v > 9) { carry = 1; v -= 10; } else carry = 0;
        sum.d[ps--] = (unsigned char)v;
    }
    if (carry == 1) sum.d[ps] += 1;
    rm_leading_zeros(sum);
    return sum;
}

// n1 - n2, magnitudes only, n1 the larger.
Num do_sub(const Num& n1, const Num& n2, int scale_min) {
    int diff_len = std::max(n1.len, n2.len);
    int diff_scale = std::max(n1.scale, n2.scale);
    int min_len = std::min(n1.len, n2.len);
    int min_scale = std::min(n1.scale, n2.scale);
    Num diff = new_num(diff_len, std::max(diff_scale, scale_min));
    long p1 = n1.len + n1.scale - 1, p2 = n2.len + n2.scale - 1;
    long pd = diff_len + diff_scale - 1;
    int borrow = 0;
    if (n1.scale != min_scale) {
        for (int k = n1.scale - min_scale; k > 0; k--) diff.d[pd--] = n1.d[p1--];
    } else {
        for (int k = n2.scale - min_scale; k > 0; k--) {
            int v = -n2.d[p2--] - borrow;
            if (v < 0) { v += 10; borrow = 1; } else borrow = 0;
            diff.d[pd--] = (unsigned char)v;
        }
    }
    for (int k = 0; k < min_len + min_scale; k++) {
        int v = n1.d[p1--] - n2.d[p2--] - borrow;
        if (v < 0) { v += 10; borrow = 1; } else borrow = 0;
        diff.d[pd--] = (unsigned char)v;
    }
    if (diff_len != min_len) {
        for (int k = diff_len - min_len; k > 0; k--) {
            int v = n1.d[p1--] - borrow;
            if (v < 0) { v += 10; borrow = 1; } else borrow = 0;
            diff.d[pd--] = (unsigned char)v;
        }
    }
    rm_leading_zeros(diff);
    return diff;
}

Num zero_with_scale(int scale) { return new_num(1, scale); }

Num sub(const Num& n1, const Num& n2, int scale_min) {
    Num diff;
    if (n1.neg != n2.neg) {
        diff = do_add(n1, n2, scale_min);
        diff.neg = n1.neg;
    } else {
        switch (do_compare(n1, n2, false, false)) {
            case -1:
                diff = do_sub(n2, n1, scale_min);
                diff.neg = !n2.neg;
                break;
            case 0:
                diff = zero_with_scale(std::max(scale_min, std::max(n1.scale, n2.scale)));
                break;
            default:
                diff = do_sub(n1, n2, scale_min);
                diff.neg = n1.neg;
                break;
        }
    }
    return diff;
}

Num add(const Num& n1, const Num& n2, int scale_min) {
    Num sum;
    if (n1.neg == n2.neg) {
        sum = do_add(n1, n2, scale_min);
        sum.neg = n1.neg;
    } else {
        switch (do_compare(n1, n2, false, false)) {
            case -1:
                sum = do_sub(n2, n1, scale_min);
                sum.neg = n2.neg;
                break;
            case 0:
                sum = zero_with_scale(std::max(scale_min, std::max(n1.scale, n2.scale)));
                break;
            default:
                sum = do_sub(n1, n2, scale_min);
                sum.neg = n1.neg;
                break;
        }
    }
    return sum;
}

// The exact product of two digit strings, as la+lb+1 digits (the first is 0).
// Works in base 10000 limbs; the answer is the same digits GNU's gets.
std::vector<unsigned char> mul_digits(const std::vector<unsigned char>& a, int la, const std::vector<unsigned char>& b, int lb) {
    static const uint32_t pw[4] = {1, 10, 100, 1000};
    auto limbs = [](const std::vector<unsigned char>& x, int n) {
        std::vector<uint32_t> r(((size_t)n + 3) / 4, 0);
        for (int i = 0; i < n; i++) r[i / 4] += x[n - 1 - i] * pw[i % 4];
        return r;
    };
    std::vector<uint32_t> A = limbs(a, la), B = limbs(b, lb);
    std::vector<uint32_t> acc(A.size() + B.size() + 1, 0);
    for (size_t i = 0; i < A.size(); i++) {
        if (!A[i]) continue;
        uint64_t carry = 0;
        for (size_t j = 0; j < B.size(); j++) {
            uint64_t v = acc[i + j] + (uint64_t)A[i] * B[j] + carry;
            acc[i + j] = (uint32_t)(v % 10000);
            carry = v / 10000;
        }
        for (size_t k = i + B.size(); carry; k++) {
            uint64_t v = acc[k] + carry;
            acc[k] = (uint32_t)(v % 10000);
            carry = v / 10000;
        }
    }
    int total = la + lb + 1;
    std::vector<unsigned char> out((size_t)total, 0);
    for (int i = 0; i < total; i++) {
        size_t li = (size_t)i / 4;
        if (li >= acc.size()) break;
        out[total - 1 - i] = (unsigned char)(acc[li] / pw[i % 4] % 10);
    }
    return out;
}

Num multiply(const Num& n1, const Num& n2, int scale) {
    int len1 = n1.len + n1.scale, len2 = n2.len + n2.scale;
    int full_scale = n1.scale + n2.scale;
    int prod_scale = std::min(full_scale, std::max(scale, std::max(n1.scale, n2.scale)));
    Num p;
    p.d = mul_digits(n1.d, len1, n2.d, len2);
    p.neg = n1.neg != n2.neg;
    p.len = len2 + len1 + 1 - full_scale;
    p.scale = prod_scale;
    p.d.resize((size_t)p.len + p.scale);
    rm_leading_zeros(p);
    if (is_zero(p)) p.neg = false;
    return p;
}

// NUM (SIZE digits) times one digit into RESULT; NUM and RESULT may be the
// same. A carry out of the top goes to result[-1], as in GNU's.
void one_mult(const unsigned char* num, int size, int digit, unsigned char* result) {
    if (digit == 0) {
        memset(result, 0, (size_t)size);
    } else if (digit == 1) {
        memmove(result, num, (size_t)size);
    } else {
        const unsigned char* np = num + size - 1;
        unsigned char* rp = result + size - 1;
        int carry = 0;
        while (size-- > 0) {
            int v = *np-- * digit + carry;
            *rp-- = (unsigned char)(v % 10);
            carry = v / 10;
        }
        if (carry != 0) *rp = (unsigned char)carry;
    }
}

// n1 / n2 to `scale` digits, truncated. False when n2 is zero.
bool divide(const Num& n1, const Num& n2, Num& quot, int scale) {
    if (is_zero(n2)) return false;
    unsigned scale2 = (unsigned)n2.scale;
    long n2p = n2.len + (long)scale2 - 1;
    while (scale2 > 0 && n2.d[n2p--] == 0) scale2--;
    unsigned len1 = (unsigned)n1.len + scale2;
    int scale1 = n1.scale - (int)scale2;
    unsigned extra = scale1 < scale ? (unsigned)(scale - scale1) : 0;
    std::vector<unsigned char> num1((size_t)n1.len + n1.scale + extra + 2, 0);
    memcpy(num1.data() + 1, n1.d.data(), (size_t)n1.len + n1.scale);
    unsigned len2 = (unsigned)n2.len + scale2;
    std::vector<unsigned char> num2((size_t)len2 + 1, 0);
    memcpy(num2.data(), n2.d.data(), len2);
    unsigned char* n2ptr = num2.data();
    while (*n2ptr == 0) {
        n2ptr++;
        len2--;
    }
    unsigned qdigits;
    bool zero;
    if (len2 > len1 + (unsigned)scale) {
        qdigits = (unsigned)scale + 1;
        zero = true;
    } else {
        zero = false;
        qdigits = len2 > len1 ? (unsigned)scale + 1 : len1 - len2 + (unsigned)scale + 1;
    }
    Num qval = new_num((int)(qdigits - (unsigned)scale), scale);
    std::vector<unsigned char> mval((size_t)len2 + 1, 0);
    if (!zero) {
        unsigned norm = 10 / ((unsigned)*n2ptr + 1);
        if (norm != 1) {
            one_mult(num1.data(), (int)(len1 + (unsigned)scale1 + extra + 1), (int)norm, num1.data());
            one_mult(n2ptr, (int)len2, (int)norm, n2ptr);
        }
        unsigned qdig = 0;
        unsigned char* qptr = qval.d.data() + (len2 > len1 ? len2 - len1 : 0);
        while (qdig <= len1 + (unsigned)scale - len2) {
            unsigned qguess;
            if (*n2ptr == num1[qdig])
                qguess = 9;
            else
                qguess = (num1[qdig] * 10 + num1[qdig + 1]) / *n2ptr;
            if (n2ptr[1] * qguess > (num1[qdig] * 10 + num1[qdig + 1] - *n2ptr * qguess) * 10 + num1[qdig + 2]) {
                qguess--;
                if (n2ptr[1] * qguess > (num1[qdig] * 10 + num1[qdig + 1] - *n2ptr * qguess) * 10 + num1[qdig + 2]) qguess--;
            }
            unsigned borrow = 0;
            if (qguess != 0) {
                mval[0] = 0;
                one_mult(n2ptr, (int)len2, (int)qguess, mval.data() + 1);
                unsigned char* p1 = num1.data() + qdig + len2;
                unsigned char* p2 = mval.data() + len2;
                for (unsigned k = 0; k < len2 + 1; k++) {
                    int v = (int)*p1 - (int)*p2-- - (int)borrow;
                    if (v < 0) { v += 10; borrow = 1; } else borrow = 0;
                    *p1-- = (unsigned char)v;
                }
            }
            if (borrow == 1) {
                qguess--;
                unsigned char* p1 = num1.data() + qdig + len2;
                unsigned char* p2 = n2ptr + len2 - 1;
                unsigned carry = 0;
                for (unsigned k = 0; k < len2; k++) {
                    int v = (int)*p1 + (int)*p2-- + (int)carry;
                    if (v > 9) { v -= 10; carry = 1; } else carry = 0;
                    *p1-- = (unsigned char)v;
                }
                if (carry == 1) *p1 = (unsigned char)((*p1 + 1) % 10);
            }
            *qptr++ = (unsigned char)qguess;
            qdig++;
        }
    }
    qval.neg = n1.neg != n2.neg;
    if (is_zero(qval)) qval.neg = false;
    rm_leading_zeros(qval);
    quot = qval;
    return true;
}

bool divmod(const Num& num1, const Num& num2, Num* quot, Num& rem, int scale) {
    if (is_zero(num2)) return false;
    int rscale = std::max(num1.scale, num2.scale + scale);
    Num temp;
    divide(num1, num2, temp, scale);
    Num quotient;
    if (quot) quotient = temp;
    temp = multiply(temp, num2, rscale);
    Num r = sub(num1, temp, rscale);
    rem = r;
    if (quot) *quot = quotient;
    return true;
}

bool modulo(const Num& a, const Num& b, Num& result, int scale) { return divmod(a, b, nullptr, result, scale); }

long long num2long(const Num& n) {
    long long val = 0;
    int i;
    size_t k = 0;
    for (i = n.len; i > 0 && val <= LLONG_MAX / 10; i--) val = val * 10 + n.d[k++];
    if (i > 0) val = 0;
    if (val < 0) val = 0;
    return n.neg ? -val : val;
}

Num int2num(long long val) {
    bool neg = val < 0;
    unsigned long long v = neg ? 0ULL - (unsigned long long)val : (unsigned long long)val;
    std::vector<unsigned char> rev;
    do {
        rev.push_back((unsigned char)(v % 10));
        v /= 10;
    } while (v != 0);
    Num n = new_num((int)rev.size(), 0);
    n.neg = neg;
    for (size_t i = 0; i < rev.size(); i++) n.d[i] = rev[rev.size() - 1 - i];
    return n;
}

// GNU's report hook for raise(): a runtime warning or error.
struct Reporter {
    virtual void rt_warn(const std::string& m) = 0;
    virtual void rt_error(const std::string& m) = 0;
    virtual ~Reporter() = default;
};

Num raise(const Num& num1, const Num& num2, int scale, Reporter& rep) {
    if (num2.scale != 0) rep.rt_warn("non-zero scale in exponent");
    long long exponent = num2long(num2);
    if (exponent == 0 && (num2.len > 1 || num2.d[0] != 0)) rep.rt_error("exponent too large in raise");
    if (exponent == 0) return num_one();
    bool neg;
    unsigned long long uexponent;
    long long rscale;
    if (exponent < 0) {
        neg = true;
        uexponent = 0ULL - (unsigned long long)exponent;
        rscale = scale;
    } else {
        neg = false;
        uexponent = (unsigned long long)exponent;
        unsigned long long a = (unsigned long long)num1.scale * uexponent;
        unsigned long long b = (unsigned long long)std::max(scale, num1.scale);
        rscale = (long long)std::min(a, b);
    }
    Num power = num1;
    int pwrscale = num1.scale;
    while ((uexponent & 1) == 0) {
        pwrscale = (int)((unsigned)pwrscale << 1);
        power = multiply(power, power, pwrscale);
        uexponent >>= 1;
    }
    Num temp = power;
    int calcscale = pwrscale;
    uexponent >>= 1;
    while (uexponent > 0) {
        pwrscale = (int)((unsigned)pwrscale << 1);
        power = multiply(power, power, pwrscale);
        if ((uexponent & 1) == 1) {
            calcscale = pwrscale + calcscale;
            temp = multiply(temp, power, calcscale);
        }
        uexponent >>= 1;
    }
    if (neg) {
        Num result;   // stays 0 when temp is 0: the caller reports it
        divide(num_one(), temp, result, (int)rscale);
        return result;
    }
    if (temp.scale > rscale) truncate_scale(temp, (int)rscale);
    return temp;
}

// The square root of num to `scale` digits; false for a negative number.
bool square_root(Num& num, int scale) {
    int cmp_res = compare(num, Num());
    if (cmp_res < 0) return false;
    if (cmp_res == 0) {
        num = Num();
        return true;
    }
    cmp_res = compare(num, num_one());
    if (cmp_res == 0) {
        num = num_one();
        return true;
    }
    int rscale = std::max(scale, num.scale);
    Num guess, guess1, diff;
    Num point5 = new_num(1, 1);
    point5.d[1] = 5;
    int cscale;
    if (cmp_res < 0) {
        guess = num_one();
        cscale = num.scale;
    } else {
        guess = int2num(10);
        guess1 = int2num(num.len);
        guess1 = multiply(guess1, point5, 0);
        truncate_scale(guess1, 0);
        struct Quiet : Reporter {
            void rt_warn(const std::string&) override {}
            void rt_error(const std::string&) override {}
        } quiet;
        guess = raise(guess, guess1, 0, quiet);
        guess1 = Num();
        cscale = 3;
    }
    bool done = false;
    while (!done) {
        guess1 = guess;
        divide(num, guess, guess, cscale);
        guess = add(guess, guess1, 0);
        guess = multiply(guess, point5, cscale);
        diff = sub(guess, guess1, cscale + 1);
        if (is_near_zero(diff, cscale)) {
            if (cscale < rscale + 1)
                cscale = std::min(cscale * 3, rscale + 1);
            else
                done = true;
        }
    }
    divide(guess, num_one(), num, rscale);
    return true;
}

// Prints num in base o_base through emit(ch), as POSIX bc wants it: bases up
// to 16 with the digits 0-9A-F, larger ones as space-separated decimal
// "digits" of a fixed width.
template <class Emit>
void out_long(long long val, int size, bool space, Emit& emit) {
    if (space) emit(' ');
    std::string digits = std::to_string(val);
    for (int len = (int)digits.size(); size > len; size--) emit('0');
    for (char ch : digits) emit(ch);
}

template <class Emit>
void out_num(const Num& num, int o_base, Emit& emit, bool leading_zero) {
    static const char ref_str[] = "0123456789ABCDEF";
    if (num.neg) emit('-');
    if (is_zero(num)) {
        emit('0');
        return;
    }
    if (o_base == 10) {
        size_t p = 0;
        if (num.len > 1 || num.d[0] != 0)
            for (int i = num.len; i > 0; i--) emit((char)('0' + num.d[p++]));
        else
            p++;
        if (leading_zero && is_zero(num)) emit('0');
        if (num.scale > 0) {
            emit('.');
            for (int i = 0; i < num.scale; i++) emit((char)('0' + num.d[p++]));
        }
        return;
    }
    if (leading_zero && is_zero(num)) emit('0');
    Num int_part, frac_part, cur_dig;
    divide(num, num_one(), int_part, 0);
    frac_part = sub(num, int_part, 0);
    int_part.neg = false;
    frac_part.neg = false;
    Num base = int2num(o_base);
    Num max_o_digit = int2num(o_base - 1);
    std::vector<long long> digits;
    while (!is_zero(int_part)) {
        modulo(int_part, base, cur_dig, 0);
        digits.push_back(num2long(cur_dig));
        divide(int_part, base, int_part, 0);
    }
    for (size_t i = digits.size(); i-- > 0;) {
        if (o_base <= 16)
            emit(ref_str[digits[i]]);
        else
            out_long(digits[i], max_o_digit.len, true, emit);
    }
    if (num.scale > 0) {
        emit('.');
        bool pre_space = false;
        Num t_num = num_one();
        while (t_num.len <= num.scale) {
            frac_part = multiply(frac_part, base, num.scale);
            long long fdigit = num2long(frac_part);
            int_part = int2num(fdigit);
            frac_part = sub(frac_part, int_part, 0);
            if (o_base <= 16) {
                emit(ref_str[fdigit]);
            } else {
                out_long(fdigit, max_o_digit.len, pre_space, emit);
                pre_space = true;
            }
            t_num = multiply(t_num, base, 0);
        }
    }
}

// ---------------------------------------------------------------------------
// The parser tables bison 3.8 makes from GNU bc's bc.y.

const short k_translate[] = {
    0, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 42, 52, 2, 45, 46, 40, 38, 49, 39, 2, 41,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 44, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 50, 2, 51, 43, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 47, 2, 48, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
    17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32,
    33, 34, 35, 36, 37,
};
const short k_pact[] = {
    -144, 188, -144, 392, 595, -144, -36, -144, 484, -31, -144, -144, -32, 595, -144, -11,
    -144, -10, -7, -144, -144, -6, -5, -144, -144, -144, -144, -144, -144, -144, 595, 595,
    222, -144, 2, -144, -144, -144, 676, 14, -144, -144, 131, 621, 595, -27, -144, -144,
    -144, 54, 595, -144, 676, 20, 595, 21, 595, 595, 13, 37, 569, -144, 425, 535,
    1, -144, -144, 318, -144, -144, 595, 595, 595, 595, 595, 595, 595, -144, -144, -23,
    41, 36, 676, 39, 43, 436, 595, 445, 595, 485, 494, -144, -144, -144, -144, 40,
    676, -144, 270, 535, -144, -144, 595, 595, -22, 51, 51, 4, 4, 4, 4, 595,
    105, -144, 647, -144, 23, -144, 53, 676, -144, 676, -144, -144, 569, -144, -144, 131,
    123, -22, -144, -20, 676, 45, 91, 94, 57, 55, -144, 102, 60, -144, 352, 56,
    58, 65, 102, 24, 595, -144, 535, 102, -144, -144, 67, 68, 69, 70, 115, 116,
    81, 109, 535, -144, -144, 132, 86, 88, 89, -144, -144, -144, -144, -144, 7, -144,
    92, 97, 595, 102, -144, 23, -144, -144, -144, 99, 535, 12, 222, -144, -144, -144,
    -144, 9, 102, -144, 535, -144,
};
const short k_defact[] = {
    2, 0, 1, 0, 0, 24, 103, 93, 0, 52, 25, 27, 0, 75, 30, 0,
    37, 0, 107, 105, 106, 0, 0, 21, 28, 109, 26, 41, 22, 108, 0, 0,
    0, 3, 0, 10, 19, 5, 23, 92, 6, 20, 83, 67, 0, 103, 107, 96,
    53, 0, 0, 29, 76, 0, 0, 0, 0, 0, 0, 0, 0, 91, 0, 0,
    0, 14, 4, 0, 79, 81, 0, 0, 0, 0, 0, 0, 0, 77, 97, 103,
    0, 68, 69, 0, 0, 0, 73, 0, 0, 0, 0, 101, 102, 45, 42, 43,
    46, 94, 0, 17, 40, 11, 0, 0, 84, 85, 86, 87, 88, 89, 90, 0,
    0, 95, 0, 104, 54, 98, 0, 74, 35, 38, 99, 100, 0, 16, 18, 80,
    82, 78, 70, 103, 71, 59, 0, 0, 0, 55, 31, 7, 0, 44, 0, 0,
    0, 0, 7, 0, 73, 8, 0, 7, 72, 60, 0, 0, 0, 63, 0, 0,
    0, 47, 0, 61, 62, 110, 0, 0, 0, 32, 48, 36, 39, 111, 56, 64,
    0, 0, 73, 7, 112, 0, 50, 65, 66, 0, 0, 0, 0, 33, 49, 57,
    58, 0, 7, 51, 0, 34,
};
const short k_pgoto[] = {
    -144, -144, -144, -143, -144, -39, 0, -3, -144, -144, -144, -144, -144, -144, -144, -144,
    27, -144, -144, -144, -144, -144, -144, -144, -144, -29, -144, -144, -141, -144, -2, -144,
    -144, -144, 145, -144,
};
const short k_defgoto[] = {
    0, 1, 33, 150, 34, 64, 65, 36, 53, 148, 178, 194, 139, 55, 140, 60,
    94, 95, 171, 179, 37, 188, 49, 136, 182, 137, 80, 81, 118, 51, 38, 111,
    102, 103, 39, 174,
};
const short k_table[] = {
    41, 35, 42, 156, 98, 66, 48, 160, 162, 43, 180, 52, 98, 50, 44, 191,
    71, 72, 73, 74, 75, 76, 43, 44, 77, 43, 78, 112, 61, 62, 142, 133,
    157, 181, 54, 56, 186, 185, 57, 58, 59, 82, 83, 68, 69, 99, 67, 76,
    85, 100, 70, 196, 87, 99, 89, 90, 192, 195, 96, 91, 41, 147, 84, 134,
    158, 86, 88, 101, 104, 105, 106, 107, 108, 109, 110, 135, 159, 71, 72, 73,
    74, 75, 76, 92, 119, 114, 121, 113, 116, 124, 115, 73, 74, 75, 76, 143,
    126, 138, 125, 144, 127, 128, 145, 146, 147, 149, 151, 153, 154, 129, 83, 4,
    132, 6, 7, 155, 165, 8, 163, 164, 166, 12, 96, 167, 168, 169, 17, 68,
    18, 19, 20, 170, 21, 22, 70, 173, 25, 175, 176, 177, 83, 29, 70, 183,
    30, 189, 119, 161, 184, 193, 31, 141, 187, 47, 0, 0, 130, 0, 0, 172,
    0, 71, 72, 73, 74, 75, 76, 0, 0, 71, 72, 73, 74, 75, 76, 0,
    119, 0, 0, 0, 0, 0, 0, 190, 0, 0, 0, 0, 2, 3, 0, -9,
    0, 197, 4, 5, 6, 7, 0, 0, 8, 9, 10, 11, 12, 13, 14, 15,
    16, 17, 0, 18, 19, 20, 0, 21, 22, 23, 24, 25, 26, 27, 28, 63,
    29, -13, 0, 30, 4, 5, 6, 7, -9, 31, 8, 32, 10, 11, 12, 13,
    14, 15, 16, 17, 0, 18, 19, 20, 0, 21, 22, 23, 24, 25, 26, 27,
    28, 0, 29, 0, 0, 30, 0, 0, 0, 0, -13, 31, 0, 32, -13, 63,
    0, -15, 0, 0, 4, 5, 6, 7, 0, 0, 8, 0, 10, 11, 12, 13,
    14, 15, 16, 17, 0, 18, 19, 20, 0, 21, 22, 23, 24, 25, 26, 27,
    28, 0, 29, 0, 0, 30, 0, 0, 0, 0, -15, 31, 0, 32, -15, 63,
    0, -12, 0, 0, 4, 5, 6, 7, 0, 0, 8, 0, 10, 11, 12, 13,
    14, 15, 16, 17, 0, 18, 19, 20, 0, 21, 22, 23, 24, 25, 26, 27,
    28, 0, 29, 0, 0, 30, 4, 0, 6, 7, -12, 31, 8, 32, 0, 0,
    12, 0, 0, 0, 0, 17, 0, 18, 19, 20, 0, 21, 22, 0, 0, 25,
    0, 0, 0, 0, 29, 0, 0, 30, 0, 0, 0, 40, 0, 31, 4, 5,
    6, 7, 0, 152, 8, 0, 10, 11, 12, 13, 14, 15, 16, 17, 0, 18,
    19, 20, 0, 21, 22, 23, 24, 25, 26, 27, 28, 0, 29, 68, 69, 30,
    0, 0, 0, 0, 70, 31, 0, 32, 68, 69, 0, 0, 0, 0, 0, 70,
    0, 68, 69, 0, 0, 0, 0, 0, 70, 0, 0, 0, 0, 0, 0, 71,
    72, 73, 74, 75, 76, 0, 0, 97, 0, 0, 71, 72, 73, 74, 75, 76,
    0, 0, 117, 71, 72, 73, 74, 75, 76, 68, 69, 120, 45, 0, 0, 0,
    70, 0, 68, 69, 0, 0, 0, 0, 0, 70, 0, 46, 19, 20, 0, 0,
    0, 0, 0, 25, 0, 0, 0, 0, 29, 0, 0, 71, 72, 73, 74, 75,
    76, 0, 0, 122, 71, 72, 73, 74, 75, 76, 0, 0, 123, 4, 5, 6,
    7, 0, 0, 8, 0, 10, 11, 12, 13, 14, 15, 16, 17, 0, 18, 19,
    20, 0, 21, 22, 23, 24, 25, 26, 27, 28, 0, 29, 0, 0, 30, 4,
    93, 6, 7, 0, 31, 8, 32, 0, 0, 12, 0, 0, 0, 0, 17, 0,
    18, 19, 20, 0, 21, 22, 0, 0, 25, 4, 0, 6, 7, 29, 0, 8,
    30, 0, 0, 12, 0, 0, 31, 0, 17, 0, 18, 19, 20, 0, 21, 22,
    0, 0, 25, 4, 0, 79, 7, 29, 0, 8, 30, 0, 0, 12, 0, 0,
    31, 0, 17, 0, 18, 19, 20, 0, 21, 22, 0, 0, 25, 4, 0, 131,
    7, 29, 0, 8, 30, 0, 0, 12, 0, 0, 31, 0, 17, 0, 18, 19,
    20, 0, 21, 22, 0, 0, 25, 0, 68, 69, 0, 29, 0, 0, 30, 70,
    0, 0, 0, 0, 31, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 71, 72, 73, 74, 75, 76,
};
const short k_check[] = {
    3, 1, 4, 146, 3, 3, 37, 148, 151, 45, 3, 13, 3, 45, 50, 3,
    38, 39, 40, 41, 42, 43, 45, 50, 10, 45, 12, 50, 30, 31, 50, 8,
    8, 26, 45, 45, 179, 178, 45, 45, 45, 43, 44, 4, 5, 44, 44, 43,
    50, 48, 11, 194, 54, 44, 56, 57, 44, 48, 60, 46, 63, 49, 8, 40,
    40, 45, 45, 67, 70, 71, 72, 73, 74, 75, 76, 52, 52, 38, 39, 40,
    41, 42, 43, 46, 86, 49, 88, 46, 45, 49, 51, 40, 41, 42, 43, 50,
    99, 44, 98, 8, 102, 103, 8, 46, 49, 3, 46, 51, 50, 111, 112, 6,
    114, 8, 9, 50, 47, 12, 51, 51, 50, 16, 124, 8, 8, 44, 21, 4,
    23, 24, 25, 22, 27, 28, 11, 3, 31, 51, 50, 50, 142, 36, 11, 51,
    39, 46, 148, 150, 51, 188, 45, 124, 181, 8, -1, -1, 51, -1, -1, 162,
    -1, 38, 39, 40, 41, 42, 43, -1, -1, 38, 39, 40, 41, 42, 43, -1,
    178, -1, -1, -1, -1, -1, -1, 186, -1, -1, -1, -1, 0, 1, -1, 3,
    -1, 196, 6, 7, 8, 9, -1, -1, 12, 13, 14, 15, 16, 17, 18, 19,
    20, 21, -1, 23, 24, 25, -1, 27, 28, 29, 30, 31, 32, 33, 34, 1,
    36, 3, -1, 39, 6, 7, 8, 9, 44, 45, 12, 47, 14, 15, 16, 17,
    18, 19, 20, 21, -1, 23, 24, 25, -1, 27, 28, 29, 30, 31, 32, 33,
    34, -1, 36, -1, -1, 39, -1, -1, -1, -1, 44, 45, -1, 47, 48, 1,
    -1, 3, -1, -1, 6, 7, 8, 9, -1, -1, 12, -1, 14, 15, 16, 17,
    18, 19, 20, 21, -1, 23, 24, 25, -1, 27, 28, 29, 30, 31, 32, 33,
    34, -1, 36, -1, -1, 39, -1, -1, -1, -1, 44, 45, -1, 47, 48, 1,
    -1, 3, -1, -1, 6, 7, 8, 9, -1, -1, 12, -1, 14, 15, 16, 17,
    18, 19, 20, 21, -1, 23, 24, 25, -1, 27, 28, 29, 30, 31, 32, 33,
    34, -1, 36, -1, -1, 39, 6, -1, 8, 9, 44, 45, 12, 47, -1, -1,
    16, -1, -1, -1, -1, 21, -1, 23, 24, 25, -1, 27, 28, -1, -1, 31,
    -1, -1, -1, -1, 36, -1, -1, 39, -1, -1, -1, 3, -1, 45, 6, 7,
    8, 9, -1, 51, 12, -1, 14, 15, 16, 17, 18, 19, 20, 21, -1, 23,
    24, 25, -1, 27, 28, 29, 30, 31, 32, 33, 34, -1, 36, 4, 5, 39,
    -1, -1, -1, -1, 11, 45, -1, 47, 4, 5, -1, -1, -1, -1, -1, 11,
    -1, 4, 5, -1, -1, -1, -1, -1, 11, -1, -1, -1, -1, -1, -1, 38,
    39, 40, 41, 42, 43, -1, -1, 46, -1, -1, 38, 39, 40, 41, 42, 43,
    -1, -1, 46, 38, 39, 40, 41, 42, 43, 4, 5, 46, 8, -1, -1, -1,
    11, -1, 4, 5, -1, -1, -1, -1, -1, 11, -1, 23, 24, 25, -1, -1,
    -1, -1, -1, 31, -1, -1, -1, -1, 36, -1, -1, 38, 39, 40, 41, 42,
    43, -1, -1, 46, 38, 39, 40, 41, 42, 43, -1, -1, 46, 6, 7, 8,
    9, -1, -1, 12, -1, 14, 15, 16, 17, 18, 19, 20, 21, -1, 23, 24,
    25, -1, 27, 28, 29, 30, 31, 32, 33, 34, -1, 36, -1, -1, 39, 6,
    7, 8, 9, -1, 45, 12, 47, -1, -1, 16, -1, -1, -1, -1, 21, -1,
    23, 24, 25, -1, 27, 28, -1, -1, 31, 6, -1, 8, 9, 36, -1, 12,
    39, -1, -1, 16, -1, -1, 45, -1, 21, -1, 23, 24, 25, -1, 27, 28,
    -1, -1, 31, 6, -1, 8, 9, 36, -1, 12, 39, -1, -1, 16, -1, -1,
    45, -1, 21, -1, 23, 24, 25, -1, 27, 28, -1, -1, 31, 6, -1, 8,
    9, 36, -1, 12, 39, -1, -1, 16, -1, -1, 45, -1, 21, -1, 23, 24,
    25, -1, 27, 28, -1, -1, 31, -1, 4, 5, -1, 36, -1, -1, 39, 11,
    -1, -1, -1, -1, 45, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
    -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, 38, 39, 40, 41, 42, 43,
};
const short k_r1[] = {
    0, 53, 54, 54, 55, 55, 55, 56, 56, 57, 57, 57, 57, 58, 58, 58,
    58, 58, 58, 59, 59, 60, 60, 60, 60, 60, 60, 60, 60, 60, 61, 62,
    63, 64, 60, 65, 60, 66, 67, 60, 60, 68, 60, 69, 69, 70, 70, 71,
    72, 71, 74, 73, 75, 75, 76, 76, 77, 77, 77, 78, 78, 78, 78, 78,
    78, 78, 78, 79, 79, 80, 80, 80, 80, 81, 81, 82, 82, 84, 83, 85,
    83, 86, 83, 83, 83, 83, 83, 83, 83, 83, 83, 83, 83, 83, 83, 83,
    83, 83, 83, 83, 83, 83, 83, 87, 87, 87, 87, 87, 87, 87, 88, 88,
    88,
};
const short k_r2[] = {
    0, 2, 0, 2, 2, 1, 2, 0, 1, 0, 1, 3, 2, 0, 1, 2,
    3, 2, 3, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 2, 0, 0,
    0, 0, 14, 0, 8, 0, 0, 8, 3, 0, 3, 1, 3, 1, 1, 0,
    0, 4, 0, 13, 0, 1, 0, 1, 0, 3, 3, 1, 3, 4, 4, 3,
    5, 6, 6, 0, 1, 1, 3, 3, 5, 0, 1, 0, 1, 0, 4, 0,
    4, 0, 4, 2, 3, 3, 3, 3, 3, 3, 3, 2, 1, 1, 3, 4,
    2, 2, 4, 4, 4, 3, 3, 1, 4, 1, 1, 1, 1, 1, 0, 1,
    2,
};
const int kFinal = 2;
const int kLast = 719;
const int kNtokens = 53;
const int kPactNinf = -144;
const int kTableNinf = -16;
const int kMaxutok = 292;


// GNU bc's math library (-l), as `bc -c libmath.b` compiles it: the byte
// code GNU builds into the program.
const char* const kLibmath[] = {
    "@iK20:s2:p@r",
    "@iF1,5.6,7,8,9,10,11,12,13,14,15[l0:KA:#Z1:l0:s7:pKA:s0:pl5:C1,0:",
    "s14:pl7:s0:pl14:RN1:l5:0<Z2:1s12:pl5:ns5:pN2:l2:s15:pK6:l15:+",
    "K.44:l5:*+s13:pl5:cS1+s2:pN3:l5:1>Z4:l10:1+s10:pl5:K2:/s5:pl2:",
    "1+s2:pJ3:N4:l13:s2:p1l5:+s14:pl5:s6:p1s8:pK2:s11:pN6:1B7:J5:N8:",
    "l11:i11:pJ6:N7:l6:l5:*s6:l8:l11:*s8:/s9:pl9:0=Z9:l10:0>Z10:N11:",
    "l10:d10:Z12:l14:l14:*s14:pJ11:N12:N10:l15:s2:pl12:Z13:1l14:/R",
    "N13:l14:1/RN9:l14:l9:+s14:pJ8:N5:0R]@r",
    "@iF2,5.7,9,10,11,12,13,14,15[l0:KA:#Z1:l0:s7:pKA:s0:pl5:C2,0:",
    "s14:pl7:s0:pl14:RN1:l5:0{Z2:1K10:l2:^-1/RN2:l2:s15:pK6:l2:+s2:",
    "pK2:s10:p0s11:pN3:l5:K2:}Z4:l10:K2:*s10:pl5:cRs5:pJ3:N4:N5:l5:",
    "K.5:{Z6:l10:K2:*s10:pl5:cRs5:pJ5:N6:l5:1-l5:1+/s13:s14:pl13:l13:",
    "*s12:pK3:s11:pN8:1B9:J7:N10:l11:K2:+s11:pJ8:N9:l13:l12:*s13:l11:",
    "/s9:pl9:0=Z11:l10:l14:*s14:pl15:s2:pl14:1/RN11:l14:l9:+s14:pJ10:N7:",
    "0R]@r",
    "@iF3,5.7,9,11,12,13,16,14,15[l0:KA:#Z1:l0:s7:pKA:s0:pl5:C3,0:",
    "s14:pl7:s0:pl14:RN1:l2:s15:pK1.1:l15:*K2:+s2:p1C4,0:s14:pl5:0",
    "<Z2:1s12:pl5:ns5:pN2:0s2:pl5:l14:/K2:+K4:/s13:pl5:K4:l13:*l14:",
    "*-s5:pl13:K2:%Z3:l5:ns5:pN3:l15:K2:+s2:pl5:s9:s14:pl5:nl5:*s16:",
    "pK3:s11:pN5:1B6:J4:N7:l11:K2:+s11:pJ5:N6:l9:l16:l11:l11:1-*/*",
    "s9:pl9:0=Z8:l15:s2:pl12:Z9:l14:n1/RN9:l14:1/RN8:l14:l9:+s14:p",
    "J7:N4:0R]@r",
    "@iF5,5.7,14,15[l0:KA:#Z1:l0:s7:pKA:s0:pl5:C5,0:s14:pl7:s0:pl14:",
    "RN1:l2:s15:pl2:K1.2:*s2:pl5:1C4,0:K2:*+C3,0:s14:pl15:s2:pl14:",
    "1/R0R]@r",
    "@iF4,5.6,7,9,10,11,12,13,16,14,15[l0:KA:#Z1:l0:s7:pKA:s0:pl5:",
    "C4,0:s14:pl7:s0:pl14:RN1:1s12:pl5:0<Z2:1ns12:pl5:ns5:pN2:l5:1",
    "=Z3:l2:K25:{Z4:K.7853981633974483096156608:l12:/RN4:l2:K40:{Z5:",
    "K.7853981633974483096156608458198757210492:l12:/RN5:l2:K60:{Z6:",
    "K.785398163397448309615660845819875721049292349843776455243736",
    ":l12:/RN6:N3:l5:K.2:=Z7:l2:K25:{Z8:K.1973955598498807583700497",
    ":l12:/RN8:l2:K40:{Z9:K.1973955598498807583700497651947902934475",
    ":l12:/RN9:l2:K60:{Z10:K.197395559849880758370049765194790293447585103787852101517688",
    ":l12:/RN10:N7:l2:s15:pl5:K.2:>Z11:l15:K5:+s2:pK.2:C4,0:s6:pN11:",
    "l15:K3:+s2:pN12:l5:K.2:>Z13:l10:1+s10:pl5:K.2:-1l5:K.2:*+/s5:",
    "pJ12:N13:l5:s13:s14:pl5:nl5:*s16:pK3:s11:pN15:1B16:J14:N17:l11:",
    "K2:+s11:pJ15:N16:l13:l16:*s13:l11:/s9:pl9:0=Z18:l15:s2:pl10:l6:",
    "*l14:+l12:/RN18:l14:l9:+s14:pJ17:N14:0R]@r",
    "@iF6,13,5.6,7,8,9,10,11,12,16,14,15[l0:KA:#Z1:l0:s7:pKA:s0:pl13:",
    "l5:C6,00:s14:pl7:s0:pl14:RN1:l2:s15:p0s2:pl13:1/s13:pl13:0<Z2:",
    "l13:ns13:pl13:K2:%1=Z3:1s12:pN3:N2:1s10:pK2:s11:pN5:l11:l13:{",
    "B6:J4:N7:l11:i11:pJ5:N6:l10:l11:*s10:pJ7:N4:K1.5:l15:*s2:pl5:",
    "l13:^K2:l13:^/l10:/s10:p1s9:s14:pl5:nl5:*K4:/s16:pK1.5:l15:*l10:",
    "cL+l10:cS-s2:p1s11:pN9:1B10:J8:N11:l11:i11:pJ9:N10:l9:l16:*l11:",
    "/l13:l11:+/s9:pl9:0=Z12:l15:s2:pl12:Z13:l10:nl14:*1/RN13:l10:",
    "l14:*1/RN12:l14:l9:+s14:pJ11:N8:0R]@r",
    nullptr,
};

const char kCopyright[] = "Copyright 1991-1994, 1997, 1998, 2000, 2004, 2006, 2008, 2012-2018, 2024 Free Software Foundation, Inc.";

enum Token {
    T_EOF = 0, ENDOFLINE = 258, AND, OR, NOT, STRING, NAME, NUMBER, ASSIGN_OP, REL_OP, INCR_DECR,
    Define, Break, Quit, Length, Return, For, If, While, Sqrt, Else, Scale, Ibase, Obase, Auto,
    Read, Random, Warranty, Halt, Last, Continue, Print, Limits, UNARY_MINUS, HistoryVar, Void
};

// Expression flags the grammar passes up.
const int EX_ASSGN = 0, EX_REG = 1, EX_COMP = 2, EX_PAREN = 4, EX_VOID = 8, EX_EMPTY = 16;
enum { SIMPLE, ARRAY, FUNCT, FUNCTDEF };
const int kMaxStore = 32767;
const long kDimMax = 16777215;
const int kBaseMax = INT_MAX, kScaleMax = INT_MAX;

struct Arg {
    int name;
    bool is_var;
};
// GNU's argument lists are linked lists built by pushing on the front;
// index 0 here is the head.
using ArgList = std::vector<Arg>;

struct Val {
    std::string s;
    int c = 0;
    int i = 0;
    ArgList a;
};

struct Function {
    bool defined = false, is_void = false;
    std::vector<unsigned char> body;
    std::vector<unsigned long> labels;
    ArgList params, autos;
};

using ArrayData = std::map<long, Num>;
struct ArrayVar {
    std::shared_ptr<ArrayData> value;
    bool param = false;
};

struct Exit {
    int code;
};

class Bc : public Reporter {
public:
    explicit Bc(Cmd& c) : c_(c) {}
    int main(const std::vector<std::string>& args);

    void rt_warn(const std::string& m) override {
        err("Runtime warning (func=" + fname(pc.func) + ", adr=" + std::to_string((int)pc.addr) + "): " + m + "\n");
    }
    void rt_error(const std::string& m) override {
        err("Runtime error (func=" + fname(pc.func) + ", adr=" + std::to_string((int)pc.addr) + "): " + m + "\n");
        runtime_error = true;
    }

private:
    Cmd& c_;
    std::string& out() { return c_.out; }
    void err(const std::string& s) { live_err(c_, s); }
    void put(const std::string& s) { out() += s; }

    // Options.
    bool compile_only = false, interactive = false, use_math = false, quiet = false;
    bool std_only = false, warn_not_std = false;
    int line_size = 70;
    std::vector<std::string> file_names;

    // Input.
    std::string text;
    size_t pos = 0;
    bool slcomment = false;
    bool is_std_in = false, first_file = true;
    std::string file_name;
    int line_no = 1;

    // Symbol table.
    struct Id {
        int a = 0, f = 0, v = 0;
    };
    std::map<std::string, Id> names;
    int next_array = 1, next_func = 1, next_var = 5;
    std::map<int, std::string> f_names, a_names, v_names;
    std::string fname(int f) {
        auto it = f_names.find(f);
        return it == f_names.end() ? "(null)" : it->second;
    }

    // Code generation.
    int break_label = 0, continue_label = 0, next_label = 1, if_label = 0;
    int out_count = 0, cur_func = -1;
    bool did_gen = false, had_error = false;
    int errstatus = 0;

    // The machine.
    struct PC {
        int func = 0;
        unsigned long addr = 0;
    };
    std::vector<Function> functions;
    std::vector<std::vector<Num>> variables;
    std::vector<std::vector<ArrayVar>> arrays;
    std::vector<Num> ex_stack;
    std::vector<long> fn_stack;
    int i_base = 10, o_base = 10, scale = 0, n_history = -1;
    bool c_code = false, runtime_error = false, interrupted = false;
    PC pc, load_adr, save_adr;
    bool load_str = false, load_const = false;
    int out_col = 0;
    size_t read_pos = 0;   // where read() is in stdin
    uint32_t rnd[34 + 310];
    int rnd_i = 0;

    Function& func(int f) {
        if (f >= (int)functions.size()) functions.resize((size_t)f + 1);
        return functions[(size_t)f];
    }
    std::vector<Num>& var(int v) {
        if (v >= (int)variables.size()) variables.resize((size_t)v + 1);
        return variables[(size_t)v];
    }
    std::vector<ArrayVar>& arr(long a) {
        if (a < 0) a = 0;
        if (a >= (long)arrays.size()) arrays.resize((size_t)a + 1);
        return arrays[(size_t)a];
    }

    // ---- messages ----
    std::string where() { return (is_std_in ? std::string("(standard_in)") : file_name) + " " + std::to_string(line_no) + ": "; }
    void yyerror(const std::string& m) {
        err(where() + m + "\n");
        had_error = true;
    }
    void ct_warn(const std::string& m) {
        if (std_only) {
            err(where() + "Error: " + m + "\n");
            had_error = true;
        } else if (warn_not_std) {
            err(where() + "(Warning) " + m + "\n");
        }
    }
    void show_version() { put("bc (nxsh) works like GNU bc 1.08.2\n" + std::string(kCopyright) + "\n"); }
    void welcome() { put("This is free software with ABSOLUTELY NO WARRANTY.\nFor details type `warranty'. \n"); }
    void warranty(const std::string& prefix) {
        put("\n" + prefix);
        show_version();
        put("\n"
            "    This program is free software; you can redistribute it and/or modify\n"
            "    it under the terms of the GNU General Public License as published by\n"
            "    the Free Software Foundation; either version 3 of the License , or\n"
            "    (at your option) any later version.\n\n"
            "    This program is distributed in the hope that it will be useful,\n"
            "    but WITHOUT ANY WARRANTY; without even the implied warranty of\n"
            "    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the\n"
            "    GNU General Public License for more details.\n\n"
            "    You should have received a copy of the GNU General Public License\n"
            "    along with this program. If not, write to\n\n"
            "       The Free Software Foundation, Inc.\n"
            "       51 Franklin Street, Fifth Floor\n"
            "       Boston, MA 02110-1335  USA\n\n");
    }
    void limits() {
        put("BC_BASE_MAX     = 2147483647\n"
            "BC_DIM_MAX      = 16777215\n"
            "BC_SCALE_MAX    = 2147483647\n"
            "BC_STRING_MAX   = 2147483647\n"
            "MAX Exponent    = 9223372036854775807\n"
            "Number of vars  = 32767\n");
    }

    // ---- output with GNU's line wrapping ----
    void out_char(int ch) {
        if (ch == '\n') {
            out_col = 0;
            out().push_back('\n');
            return;
        }
        out_col++;
        if (out_col == line_size - 1 && line_size != 0) {
            out() += "\\\n";
            out_col = 1;
        }
        out().push_back((char)ch);
    }
    void out_schar(int ch) {
        if (ch == '\n') {
            out_col = 0;
            out().push_back('\n');
            return;
        }
        if (!std_only) {
            out_col++;
            if (out_col == line_size - 1 && line_size != 0) {
                out() += "\\\n";
                out_col = 1;
            }
        }
        out().push_back((char)ch);
    }

    // ---- the symbol table ----
    int lookup(const std::string& name, int kind) {
        if (name.size() != 1) ct_warn("multiple letter name - " + name);
        Id& id = names[name];
        switch (kind) {
            case ARRAY:
                if (id.a != 0) return -id.a;
                id.a = next_array++;
                if (id.a < kMaxStore) {
                    a_names[id.a] = name;
                    return -id.a;
                }
                yyerror("Too many array variables");
                throw Exit{1};
            case FUNCT:
            case FUNCTDEF:
                if (id.f != 0) {
                    // Redefining a math library function makes a new one, so
                    // the library keeps calling its own.
                    if (use_math && kind == FUNCTDEF && id.f <= 6) id.f = next_func++;
                    func(id.f);
                    return id.f;
                }
                id.f = next_func++;
                if (id.f < kMaxStore) {
                    func(id.f);
                    f_names[id.f] = name;
                    return id.f;
                }
                yyerror("Too many functions");
                throw Exit{1};
            default:
                if (id.v != 0) return id.v;
                id.v = next_var++;
                if (id.v <= kMaxStore) {
                    var(id.v);
                    v_names[id.v - 1] = name;
                    return id.v;
                }
                yyerror("Too many variables");
                throw Exit{1};
        }
    }

    // ---- argument lists ----
    static ArgList nextarg(const ArgList& args, int val, bool is_var) {
        ArgList r;
        r.reserve(args.size() + 1);
        r.push_back({val, is_var});
        r.insert(r.end(), args.begin(), args.end());
        return r;
    }
    static std::string arg_str(const ArgList& args) {
        std::string s;
        for (size_t i = args.size(); i-- > 0;) {
            if (args[i].is_var) s += "*";
            s += std::to_string(args[i].name);
            if (i != 0) s += ",";
        }
        return s;
    }
    static std::string call_str(const ArgList& args) {
        std::string s;
        for (auto& a : args) s += a.name ? '1' : '0';
        return s;
    }
    void check_params(const ArgList& params, const ArgList& autos) {
        for (size_t i = 0; i < params.size(); i++) {
            for (size_t j = i + 1; j < params.size(); j++)
                if (params[j].name == params[i].name) yyerror("duplicate parameter names");
            if (params[i].is_var) ct_warn("Variable array parameter");
        }
        for (size_t i = 0; i < autos.size(); i++) {
            for (size_t j = i + 1; j < autos.size(); j++)
                if (autos[j].name == autos[i].name) yyerror("duplicate auto variable names");
            if (autos[i].is_var) yyerror("* not allowed here");
        }
        for (auto& p : params)
            for (auto& a : autos)
                if (a.name == p.name) yyerror("variable in both parameter and auto lists");
    }

    // ---- code generation and loading (util.c, load.c) ----
    void init_gen() {
        break_label = 0;
        continue_label = 0;
        next_label = 1;
        out_count = 2;
        if (compile_only)
            put("@i");
        else
            init_load();
        had_error = false;
        did_gen = false;
    }
    void generate(const std::string& s) {
        did_gen = true;
        if (compile_only) {
            put(s);
            out_count += (int)s.size();
            if (out_count > 60) {
                put("\n");
                out_count = 0;
            }
        } else {
            load_code(s.c_str());
        }
    }
    void run_code() {
        if (!had_error && did_gen) {
            if (compile_only) {
                put("@r\n");
                out_count = 0;
            } else {
                execute();
            }
        }
        if (did_gen)
            init_gen();
        else
            had_error = false;
    }
    void clear_func(int f) {
        Function& fn = func(f);
        fn.defined = false;
        fn.body.clear();
        fn.autos.clear();
        fn.params.clear();
        fn.labels.clear();
    }
    void init_load() {
        clear_func(0);
        load_adr = PC();
        load_str = false;
        load_const = false;
    }
    void addbyte(unsigned char b) {
        if (had_error) return;
        Function& fn = func(load_adr.func);
        if (load_adr.addr >= fn.body.size()) fn.body.resize(load_adr.addr + 1);
        fn.body[load_adr.addr++] = b;
    }
    void def_label(unsigned long lab) {
        Function& fn = func(load_adr.func);
        if (lab >= fn.labels.size()) fn.labels.resize(lab + 1, 0);
        fn.labels[lab] = load_adr.addr;
    }
    static long long_val(const char*& s) {
        int val = 0;
        bool neg = false;
        if (*s == '-') {
            neg = true;
            s++;
        }
        while (*s >= '0' && *s <= '9') val = val * 10 + *s++ - '0';
        return neg ? -val : val;
    }
    void add_name(unsigned long v) {
        if (v < 128) {
            addbyte((unsigned char)v);
        } else {
            addbyte((unsigned char)(((v >> 8) & 0xff) | 0x80));
            addbyte((unsigned char)(v & 0xff));
        }
    }
    void load_code(const char* s) {
        while (*s != 0) {
            if (had_error) return;
            if (load_str) {
                if (*s == '"') load_str = false;
                addbyte((unsigned char)*s++);
                continue;
            }
            if (load_const) {
                if (*s == '\n') {
                    s++;
                } else if (*s == ':') {
                    load_const = false;
                    addbyte((unsigned char)*s++);
                } else if (*s == '.') {
                    addbyte((unsigned char)*s++);
                } else {
                    if (*s > 'F' && (warn_not_std || std_only)) {
                        if (std_only)
                            yyerror("Error in numeric constant");
                        else
                            ct_warn("Non-standard base in numeric constant");
                    }
                    if (*s >= 'A')
                        addbyte((unsigned char)(*s++ + 10 - 'A'));
                    else
                        addbyte((unsigned char)(*s++ - '0'));
                }
                continue;
            }
            switch (*s) {
                case '"':
                    load_str = true;
                    break;
                case 'N': {
                    s++;
                    long lab = long_val(s);
                    def_label((unsigned long)lab);
                    break;
                }
                case 'B':
                case 'J':
                case 'Z': {
                    addbyte((unsigned char)*s++);
                    long lab = long_val(s);
                    if (lab > 65535L) {
                        err("Program too big.\n");
                        throw Exit{1};
                    }
                    addbyte((unsigned char)(lab & 0xFF));
                    addbyte((unsigned char)(lab >> 8));
                    break;
                }
                case 'F': {
                    s++;
                    int f = (int)long_val(s);
                    clear_func(f);
                    Function& fn = func(f);
                    while (*s++ != '.') {
                        if (*s == '.') {
                            s++;
                            break;
                        }
                        if (*s == '*') {
                            s++;
                            fn.params = nextarg(fn.params, (int)long_val(s), true);
                        } else {
                            fn.params = nextarg(fn.params, (int)long_val(s), false);
                        }
                    }
                    while (*s != '[') {
                        if (*s == ',') s++;
                        fn.autos = nextarg(fn.autos, (int)long_val(s), false);
                    }
                    save_adr = load_adr;
                    load_adr.func = f;
                    load_adr.addr = 0;
                    break;
                }
                case ']':
                    func(load_adr.func).defined = true;
                    load_adr = save_adr;
                    break;
                case 'C': {
                    addbyte((unsigned char)*s++);
                    add_name((unsigned long)long_val(s));
                    if (*s == ',') s++;
                    while (*s != ':') addbyte((unsigned char)*s++);
                    addbyte(':');
                    break;
                }
                case 'c':
                    addbyte((unsigned char)*s++);
                    addbyte((unsigned char)*s);
                    break;
                case 'K':
                    addbyte((unsigned char)*s);
                    load_const = true;
                    break;
                case 'd': case 'i': case 'l': case 's':
                case 'A': case 'M': case 'L': case 'S':
                    addbyte((unsigned char)*s++);
                    add_name((unsigned long)long_val(s));
                    break;
                case '@':
                    switch (*++s) {
                        case 'i': init_load(); break;
                        case 'r': execute(); break;
                    }
                    break;
                case '\n':
                    break;
                default:
                    addbyte((unsigned char)*s);
            }
            s++;
        }
    }

    // ---- the input ----
    bool open_new_file();
    bool yywrap() { return open_new_file(); }
    int input_ch() {   // flex's input(): the next character, across files
        for (;;) {
            if (pos < text.size()) return (unsigned char)text[pos++];
            if (!yywrap()) return EOF;
        }
    }
    int lex(Val& v);

    // ---- the parser ----
    void parse();
    void action(int rule, std::vector<Val>& vs, Val& val);

    // ---- storage (storage.c) ----
    void push_copy(const Num& n) { ex_stack.push_back(n); }
    void pop() {
        if (!ex_stack.empty()) ex_stack.pop_back();
    }
    bool check_stack(size_t depth) {
        if (ex_stack.size() < depth) {
            rt_error("Stack error.");
            return false;
        }
        return true;
    }
    void fpush(long v) { fn_stack.push_back(v); }
    long fpop() {
        if (fn_stack.empty()) {
            rt_error("function stack underflow, contact maintainer.");
            return 0;
        }
        long v = fn_stack.back();
        fn_stack.pop_back();
        return v;
    }
    Num& get_var(int v) {
        auto& st = var(v);
        if (st.empty()) st.emplace_back();
        return st.back();
    }
    Num& get_array_num(long a, long idx) {
        auto& st = arr(a);
        if (st.empty()) st.emplace_back();
        if (!st.back().value) st.back().value = std::make_shared<ArrayData>();
        return (*st.back().value)[idx];
    }
    bool bad_index(const Num& n, long long idx) { return idx < 0 || idx > kDimMax || (idx == 0 && !is_zero(n)); }
    void store_var(int v);
    void load_var(int v);
    void store_array(int a) {
        if (!check_stack(2)) return;
        Num& index = ex_stack[ex_stack.size() - 2];
        long long idx = num2long(index);
        if (bad_index(index, idx)) {
            rt_error("Array " + a_names[a] + " subscript out of bounds.");
            return;
        }
        Num value = ex_stack.back();
        get_array_num(a, (long)idx) = value;
        ex_stack.pop_back();
        ex_stack.back() = value;
    }
    void load_array(int a) {
        if (!check_stack(1)) return;
        long long idx = num2long(ex_stack.back());
        if (bad_index(ex_stack.back(), idx)) {
            rt_error("Array " + a_names[a] + " subscript out of bounds.");
            return;
        }
        Num value = get_array_num(a, (long)idx);
        pop();
        push_copy(value);
    }
    void incr_decr_array(int a, bool incr) {
        if (!check_stack(1)) return;
        long long idx = num2long(ex_stack.back());
        if (bad_index(ex_stack.back(), idx)) {
            rt_error("Array " + a_names[a] + " subscript out of bounds.");
            return;
        }
        Num& n = get_array_num(a, (long)idx);
        pop();
        n = incr ? add(n, num_one(), 0) : sub(n, num_one(), 0);
    }
    void incr_var(int v);
    void decr_var(int v);
    void auto_var(int name) {
        if (name > 0)
            var(name).emplace_back();
        else
            arr(-name).push_back(ArrayVar());
    }
    void pop_vars(const ArgList& list) {
        for (auto& a : list) {
            if (a.name > 0) {
                auto& st = var(a.name);
                if (!st.empty()) st.pop_back();
            } else {
                auto& st = arr(-a.name);
                if (!st.empty()) st.pop_back();
            }
        }
    }
    void process_params(PC& p, int f);

    // ---- running (execute.c) ----
    unsigned char byte(PC& p) {
        Function& fn = functions[(size_t)p.func];
        return p.addr < fn.body.size() ? fn.body[p.addr++] : (p.addr++, 0);
    }
    int read_name(PC& p) {
        int v = byte(p);
        if (v & 0x80) v = ((v & 0x7f) << 8) + byte(p);
        return v;
    }
    void execute();
    void push_constant(bool from_program, int conv_base);
    void push_b10_const(PC& p);
    int input_char();
    void assign(bool code) { ex_stack.back() = code ? num_one() : Num(); }
    void print_num(const Num& n) {
        auto emit = [this](int ch) { out_char(ch); };
        out_num(n, o_base, emit, std_only);
    }
    long random_next() {
        // glibc's random() before srandom: GNU bc never seeds it.
        uint32_t r = rnd[rnd_i - 31] + rnd[rnd_i - 3];
        rnd[rnd_i] = r;
        rnd_i++;
        if (rnd_i == (int)(sizeof rnd / sizeof rnd[0])) {
            for (int k = 0; k < 34; k++) rnd[k] = rnd[rnd_i - 34 + k];
            rnd_i = 34;
        }
        return (long)(r >> 1);
    }
    void seed_random() {
        int32_t r[344];
        r[0] = 1;
        for (int k = 1; k < 31; k++) {
            int32_t hi = r[k - 1] / 127773, lo = r[k - 1] % 127773;
            int32_t word = 16807 * lo - 2836 * hi;
            if (word < 0) word += 2147483647;
            r[k] = word;
        }
        for (int k = 31; k < 34; k++) r[k] = r[k - 31];
        for (int k = 0; k < 34; k++) rnd[k] = (uint32_t)r[k];
        rnd_i = 34;
        for (int k = 0; k < 310; k++) random_next();
    }
};

bool Bc::open_new_file() {
    line_no = 1;
    if (is_std_in) return false;
    if (use_math && first_file) {
        // In the order of first mention: "a" is used in "s".
        for (const char* n : {"e", "l", "s", "a", "c", "j"}) lookup(n, FUNCT);
        for (const char* const* m = kLibmath; *m; m++) load_code(*m);
    }
    first_file = false;
    if (!file_names.empty()) {
        std::string name = file_names.front();
        std::string vp = c_.path(name);
        if (vfs::is_dir(vp)) {
            file_name = name;
            is_std_in = false;
            err(name + " 1: read() in flex scanner failed\n");
            throw Exit{1};
        }
        std::string data;
        if (!vfs::read_file(vp, data)) {
            err("File " + name + " is unavailable.\n");
            throw Exit{1};
        }
        file_names.erase(file_names.begin());
        text = data;
        pos = 0;
        file_name = name;
        return true;
    }
    text = c_.has_in ? *c_.in : std::string();
    pos = 0;
    read_pos = text.size();   // the scanner takes all of it, as flex does from a pipe
    is_std_in = true;
    return true;
}

// The scanner (scan.l), longest match first, keywords before names.
int Bc::lex(Val& v) {
    enum Rule { R_HASH, R_WORD, R_LAST, R_CHAR, R_AND, R_OR, R_NOT, R_ASSIGN, R_EQOP, R_REL, R_INCR,
                R_NL, R_BSNL, R_SPACE, R_COMMENT, R_STRING, R_NUMBER, R_ILLEGAL };
    auto is_digit = [](int ch) { return (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z'); };
    for (;;) {
        if (pos >= text.size()) {
            if (!yywrap()) return T_EOF;
            continue;
        }
        const size_t n = text.size();
        auto at = [&](size_t p) -> int { return p < n ? (unsigned char)text[p] : -1; };
        auto number_len = [&](size_t p) -> size_t {
            size_t i = p;
            auto digits = [&]() {
                for (;;) {
                    if (is_digit(at(i))) i++;
                    else if (at(i) == '\\' && at(i + 1) == '\n') i += 2;
                    else break;
                }
            };
            if (is_digit(at(i))) {
                i++;
                digits();
                if (at(i) == '.') {
                    i++;
                    digits();
                }
                return i - p;
            }
            if (at(i) != '.') return 0;
            i++;
            while (at(i) == '\\' && at(i + 1) == '\n') i += 2;
            if (!is_digit(at(i))) return 0;
            i++;
            digits();
            return i - p;
        };
        int ch = at(pos), nx = at(pos + 1);
        Rule rule = R_ILLEGAL;
        size_t len = 1;
        if (ch == '#') rule = R_HASH;
        else if (ch >= 'a' && ch <= 'z') {
            rule = R_WORD;
            while (pos + len < n) {
                int k = at(pos + len);
                if ((k >= 'a' && k <= 'z') || (k >= '0' && k <= '9') || k == '_') len++;
                else break;
            }
        } else if (ch == '.') {
            size_t l = number_len(pos);
            if (l) { rule = R_NUMBER; len = l; } else rule = R_LAST;
        } else if (is_digit(ch)) {
            rule = R_NUMBER;
            len = number_len(pos);
        } else if (ch == '+' || ch == '-') {
            if (nx == '=') { rule = R_ASSIGN; len = 2; }
            else if (nx == ch) { rule = R_INCR; len = 2; }
            else rule = R_CHAR;
        } else if (strchr(";(){}[],", ch) && ch) rule = R_CHAR;
        else if (ch == '^' || ch == '*' || ch == '%') {
            if (nx == '=') { rule = R_ASSIGN; len = 2; } else rule = R_CHAR;
        } else if (ch == '/') {
            if (nx == '=') { rule = R_ASSIGN; len = 2; }
            else if (nx == '*') { rule = R_COMMENT; len = 2; }
            else rule = R_CHAR;
        } else if (ch == '&') {
            if (nx == '&') { rule = R_AND; len = 2; } else rule = R_CHAR;
        } else if (ch == '|') {
            if (nx == '|') { rule = R_OR; len = 2; }
        } else if (ch == '!') {
            if (nx == '=') { rule = R_REL; len = 2; } else rule = R_NOT;
        } else if (ch == '=') {
            if (nx == '=') { rule = R_REL; len = 2; }
            else if (nx != -1 && nx != 0 && strchr("+-*/%^", nx)) { rule = R_EQOP; len = 2; }
            else rule = R_ASSIGN;
        } else if (ch == '<' || ch == '>') {
            rule = R_REL;
            if (nx == '=') len = 2;
        } else if (ch == '\n') rule = R_NL;
        else if (ch == '\\') {
            if (nx == '\n') { rule = R_BSNL; len = 2; }
        } else if (ch == ' ' || ch == '\t') {
            rule = R_SPACE;
            while (at(pos + len) == ' ' || at(pos + len) == '\t') len++;
        } else if (ch == '"') {
            size_t q = text.find('"', pos + 1);
            if (q != std::string::npos) { rule = R_STRING; len = q - pos + 1; }
        }
        if (slcomment) {
            // A comment runs to the end of the line, unless another rule
            // matches more (or as much and comes first: only "#").
            size_t lc = 0;
            while (pos + lc < n && text[pos + lc] != '\n') lc++;
            if (lc == 0) {
                pos++;
                line_no++;
                slcomment = false;
                return ENDOFLINE;
            }
            if (lc > len || (lc == len && rule != R_HASH)) {
                pos += lc;
                slcomment = false;
                continue;
            }
        }
        std::string tok = text.substr(pos, len);
        pos += len;
        switch (rule) {
            case R_HASH:
                if (!std_only)
                    slcomment = true;
                else
                    yyerror("illegal character: #");
                continue;
            case R_WORD: {
                static const std::map<std::string, int> kw = {
                    {"define", Define}, {"break", Break}, {"quit", Quit}, {"length", Length},
                    {"return", Return}, {"for", For}, {"if", If}, {"while", While}, {"sqrt", Sqrt},
                    {"scale", Scale}, {"ibase", Ibase}, {"obase", Obase}, {"auto", Auto},
                    {"else", Else}, {"read", Read}, {"random", Random}, {"halt", Halt}, {"last", Last},
                    {"void", Void}, {"history", HistoryVar}, {"warranty", Warranty},
                    {"continue", Continue}, {"print", Print}, {"limits", Limits}};
                auto it = kw.find(tok);
                if (it != kw.end()) return it->second;
                v.s = tok;
                return NAME;
            }
            case R_LAST: return Last;
            case R_CHAR: v.c = ch; return ch;
            case R_AND: return AND;
            case R_OR: return OR;
            case R_NOT: return NOT;
            case R_ASSIGN: v.c = ch; return ASSIGN_OP;
            case R_EQOP:
                v.c = '=';
                pos -= 1;   // yyless(1): the operator is scanned again
                return ASSIGN_OP;
            case R_REL: v.s = tok; return REL_OP;
            case R_INCR: v.c = ch; return INCR_DECR;
            case R_NL: line_no++; return ENDOFLINE;
            case R_BSNL: line_no++; continue;
            case R_SPACE: continue;
            case R_COMMENT:
                for (;;) {
                    int k;
                    while ((k = input_ch()) != '*' && k != EOF)
                        if (k == '\n') line_no++;
                    if (k == '*') {
                        while ((k = input_ch()) == '*') {}
                        if (k == '/') break;
                        if (k == '\n') line_no++;
                    }
                    if (k == EOF) {
                        err("EOF encountered in a comment.\n");
                        break;
                    }
                }
                continue;
            case R_STRING: {
                int count = 0;
                for (char k : tok) {
                    if (k == 0) break;
                    if (k == '\n') line_no++;
                    if (k == '"') count++;
                }
                if (count != 2) yyerror("NUL character in string.");
                v.s = tok;
                return STRING;
            }
            case R_NUMBER: {
                if (tok.back() == '.') tok.pop_back();
                size_t src = 0;
                while (src < tok.size() && tok[src] == '0') src++;
                if (src == tok.size() && src > 0) src--;
                std::string num;
                while (src < tok.size()) {
                    if (tok[src] == '\\') {
                        src += 2;
                        line_no++;
                        continue;
                    }
                    num.push_back(tok[src++]);
                }
                v.s = num;
                return NUMBER;
            }
            case R_ILLEGAL: {
                signed char sc = (signed char)ch;
                if (sc < ' ')
                    yyerror(std::string("illegal character: ^") + (char)((sc + '@') & 0xff));
                else if (sc > '~') {
                    char buf[8];
                    snprintf(buf, sizeof buf, "\\%03o", (int)sc);
                    yyerror(std::string("illegal character: ") + buf);
                } else
                    yyerror(std::string("illegal character: ") + (char)sc);
                continue;
            }
        }
    }
}

// yacc's LALR(1) driver, with its error recovery.
void Bc::parse() {
    std::vector<int> ss{0};
    std::vector<Val> vs(1);
    int state = 0, ch = -2, token = 0;
    errstatus = 0;
    Val lval;
    for (;;) {
        if (state == kFinal) return;
        int n = k_pact[state];
        bool do_default = n == kPactNinf;
        bool reduce = false;
        if (!do_default) {
            if (ch == -2) ch = lex(lval);
            if (ch <= 0) {
                ch = 0;
                token = 0;
            } else {
                token = ch <= kMaxutok ? k_translate[ch] : 2;
            }
            n += token;
            if (n < 0 || n > kLast || k_check[n] != token) {
                do_default = true;
            } else {
                n = k_table[n];
                if (n <= 0) {
                    n = -n;
                    reduce = true;
                } else {
                    if (errstatus) errstatus--;
                    state = n;
                    ss.push_back(state);
                    vs.push_back(lval);
                    ch = -2;
                    continue;
                }
            }
        }
        if (do_default) {
            n = k_defact[state];
            if (n != 0) reduce = true;
        }
        if (reduce) {
            int len = k_r2[n];
            Val val = len ? vs[vs.size() - (size_t)len] : Val();
            action(n, vs, val);
            ss.resize(ss.size() - (size_t)len);
            vs.resize(vs.size() - (size_t)len);
            vs.push_back(val);
            int lhs = k_r1[n] - kNtokens;
            int top = ss.back();
            int i = k_pgoto[lhs] + top;
            state = (0 <= i && i <= kLast && k_check[i] == top) ? k_table[i] : k_defgoto[lhs];
            ss.push_back(state);
            if (ss.size() >= 10000) {
                yyerror("memory exhausted");
                return;
            }
            continue;
        }
        // A syntax error.
        if (!errstatus) yyerror("syntax error");
        if (errstatus == 3) {
            if (ch <= 0) {
                if (ch == 0) return;
            } else {
                ch = -2;
            }
        }
        errstatus = 3;
        for (;;) {
            n = k_pact[state];
            if (n != kPactNinf) {
                n += 1;   // the error token
                if (0 <= n && n <= kLast && k_check[n] == 1) {
                    n = k_table[n];
                    if (0 < n) break;
                }
            }
            if (ss.size() == 1) return;
            ss.pop_back();
            vs.pop_back();
            state = ss.back();
        }
        vs.push_back(lval);
        state = n;
        ss.push_back(state);
    }
}

// The grammar's actions (bc.y), numbered as bison numbers the rules.
void Bc::action(int rule, std::vector<Val>& vs, Val& val) {
    auto V = [&](int k) -> Val& { return vs[vs.size() - 1 + (size_t)(long)k]; };
    auto num = [](long x) { return std::to_string(x); };
    auto void_check = [&](int a, int b, const char* what) {
        if ((a & EX_VOID) || (b & EX_VOID)) yyerror(std::string("void expression with ") + what);
    };
    auto load = [&](int name) { generate(name < 0 ? "L" + num(-name) + ":" : "l" + num(name) + ":"); };
    switch (rule) {
        case 2:
            val.i = 0;
            if (interactive && !quiet) {
                show_version();
                welcome();
            }
            break;
        case 4: run_code(); break;
        case 5: run_code(); break;
        case 6:
            errstatus = 0;
            init_gen();
            break;
        case 8: ct_warn("newline not allowed"); break;
        case 9: val.i = 0; break;
        case 13: val.i = 0; break;
        case 20: val.i = V(0).i; break;
        case 21: warranty(""); break;
        case 22: limits(); break;
        case 23:
            if (V(0).i & EX_COMP) ct_warn("comparison in expression");
            generate(V(0).i & EX_REG ? "W" : "p");
            break;
        case 24:
            val.i = 0;
            generate("w");
            generate(V(0).s);
            break;
        case 25:
            if (break_label == 0)
                yyerror("Break outside a for/while");
            else
                generate("J" + num(break_label) + ":");
            break;
        case 26:
            ct_warn("Continue statement");
            if (continue_label == 0)
                yyerror("Continue outside a for");
            else
                generate("J" + num(continue_label) + ":");
            break;
        case 27: throw Exit{0};
        case 28: generate("h"); break;
        case 29: generate("R"); break;
        case 30:
            V(0).i = break_label;
            break_label = next_label++;
            break;
        case 31:
            if (V(-1).i & EX_COMP) ct_warn("Comparison in first for expression");
            if (V(-1).i & EX_VOID) yyerror("first expression is void");
            if (!(V(-1).i & EX_EMPTY)) generate("p");
            V(-1).i = next_label++;
            generate("N" + num(V(-1).i) + ":");
            break;
        case 32:
            if (V(-1).i & EX_VOID) yyerror("second expression is void");
            if (V(-1).i & EX_EMPTY) generate("1");
            V(-1).i = next_label++;
            generate("B" + num(V(-1).i) + ":J" + num(break_label) + ":");
            val.i = continue_label;
            continue_label = next_label++;
            generate("N" + num(continue_label) + ":");
            break;
        case 33:
            if (V(-1).i & EX_COMP) ct_warn("Comparison in third for expression");
            if (V(-1).i & EX_VOID) yyerror("third expression is void");
            if (V(-1).i & EX_EMPTY)
                generate("J" + num(V(-7).i) + ":N" + num(V(-4).i) + ":");
            else
                generate("pJ" + num(V(-7).i) + ":N" + num(V(-4).i) + ":");
            break;
        case 34:
            generate("J" + num(continue_label) + ":N" + num(break_label) + ":");
            break_label = V(-13).i;
            continue_label = V(-5).i;
            break;
        case 35:
            if (V(-1).i & EX_VOID) yyerror("void expression");
            V(-1).i = if_label;
            if_label = next_label++;
            generate("Z" + num(if_label) + ":");
            break;
        case 36:
            generate("N" + num(if_label) + ":");
            if_label = V(-5).i;
            break;
        case 37:
            V(0).i = continue_label;
            continue_label = next_label++;
            generate("N" + num(continue_label) + ":");
            break;
        case 38:
            if (V(0).i & EX_VOID) yyerror("void expression");
            V(0).i = break_label;
            break_label = next_label++;
            generate("Z" + num(break_label) + ":");
            break;
        case 39:
            generate("J" + num(continue_label) + ":N" + num(break_label) + ":");
            break_label = V(-4).i;
            continue_label = V(-7).i;
            break;
        case 40: val.i = 0; break;
        case 41: ct_warn("print statement"); break;
        case 45:
            generate("O");
            generate(V(0).s);
            break;
        case 46:
            if (V(0).i & EX_VOID) yyerror("void expression in print");
            generate("P");
            break;
        case 48:
            ct_warn("else clause in if statement");
            V(0).i = next_label++;
            generate("J" + num(V(0).i) + ":N" + num(if_label) + ":");
            if_label = V(0).i;
            break;
        case 50: {
            check_params(V(-5).a, V(0).a);
            std::string params = arg_str(V(-5).a), autos = arg_str(V(0).a);
            cur_func = lookup(V(-7).s, FUNCTDEF);
            generate("F" + num(cur_func) + "," + params + "." + autos + "[");
            func(cur_func).is_void = V(-8).i != 0;
            V(-9).i = next_label;
            next_label = 1;
            break;
        }
        case 51:
            generate("0R]");
            next_label = V(-12).i;
            cur_func = -1;
            break;
        case 52: val.i = 0; break;
        case 53:
            val.i = 1;
            ct_warn("void functions");
            break;
        case 54: val.a.clear(); break;
        case 56: val.a.clear(); break;
        case 57: val.a = V(-1).a; break;
        case 58: val.a = V(-1).a; break;
        case 59: val.a = nextarg({}, lookup(V(0).s, SIMPLE), false); break;
        case 60: val.a = nextarg({}, lookup(V(-2).s, ARRAY), false); break;
        case 61:
        case 62:
            val.a = nextarg({}, lookup(V(-2).s, ARRAY), true);
            ct_warn("Call by variable arrays");
            break;
        case 63: val.a = nextarg(V(-2).a, lookup(V(0).s, SIMPLE), false); break;
        case 64: val.a = nextarg(V(-4).a, lookup(V(-2).s, ARRAY), false); break;
        case 65:
        case 66:
            val.a = nextarg(V(-5).a, lookup(V(-2).s, ARRAY), true);
            ct_warn("Call by variable arrays");
            break;
        case 67: val.a.clear(); break;
        case 69:
            if (V(0).i & EX_COMP) ct_warn("comparison in argument");
            if (V(0).i & EX_VOID) yyerror("void argument");
            val.a = nextarg({}, 0, false);
            break;
        case 70:
            generate("K" + num(-lookup(V(-2).s, ARRAY)) + ":");
            val.a = nextarg({}, 1, false);
            break;
        case 71:
            if (V(0).i & EX_COMP) ct_warn("comparison in argument");
            if (V(0).i & EX_VOID) yyerror("void argument");
            val.a = nextarg(V(-2).a, 0, false);
            break;
        case 72:
            generate("K" + num(-lookup(V(-2).s, ARRAY)) + ":");
            val.a = nextarg(V(-4).a, 1, false);
            break;
        case 73:
            val.i = EX_EMPTY;
            ct_warn("Missing expression in for statement");
            break;
        case 75:
            val.i = 0;
            generate("0");
            if (cur_func == -1) yyerror("Return outside of a function.");
            break;
        case 76:
            if (V(0).i & EX_COMP) ct_warn("comparison in return expresion");
            if (!(V(0).i & EX_PAREN)) ct_warn("return expression requires parenthesis");
            if (V(0).i & EX_VOID) yyerror("return requires non-void expression");
            if (cur_func == -1)
                yyerror("Return outside of a function.");
            else if (func(cur_func).is_void)
                yyerror("Return expression in a void function.");
            break;
        case 77:
            if (V(0).c != '=') generate(V(-1).i < 0 ? "DL" + num(-V(-1).i) + ":" : "l" + num(V(-1).i) + ":");
            break;
        case 78:
            if (V(0).i & EX_ASSGN) ct_warn("comparison in assignment");
            if (V(0).i & EX_VOID) yyerror("Assignment of a void expression");
            if (V(-2).c != '=') generate(std::string(1, (char)V(-2).c));
            generate(V(-3).i < 0 ? "S" + num(-V(-3).i) + ":" : "s" + num(V(-3).i) + ":");
            val.i = EX_ASSGN;
            break;
        case 79:
            ct_warn("&& operator");
            V(0).i = next_label++;
            generate("DZ" + num(V(0).i) + ":p");
            break;
        case 80:
            void_check(V(-3).i, V(0).i, "&&");
            generate("DZ" + num(V(-2).i) + ":p1N" + num(V(-2).i) + ":");
            val.i = (V(-3).i | V(0).i) & ~EX_PAREN;
            break;
        case 81:
            ct_warn("|| operator");
            V(0).i = next_label++;
            generate("B" + num(V(0).i) + ":");
            break;
        case 82: {
            void_check(V(-3).i, V(0).i, "||");
            int tmplab = next_label++;
            generate("B" + num(V(-2).i) + ":0J" + num(tmplab) + ":N" + num(V(-2).i) + ":1N" + num(tmplab) + ":");
            val.i = (V(-3).i | V(0).i) & ~EX_PAREN;
            break;
        }
        case 83:
            if (V(0).i & EX_VOID) yyerror("void expression with !");
            val.i = V(0).i & ~EX_PAREN;
            ct_warn("! operator");
            generate("!");
            break;
        case 84: {
            void_check(V(-2).i, V(0).i, "comparison");
            val.i = EX_REG | EX_COMP;
            const std::string& op = V(-1).s;
            switch (op[0]) {
                case '=': generate("="); break;
                case '!': generate("#"); break;
                case '<': generate(op.size() > 1 && op[1] == '=' ? "{" : "<"); break;
                case '>': generate(op.size() > 1 && op[1] == '=' ? "}" : ">"); break;
            }
            break;
        }
        case 85: case 86: case 87: case 88: case 89: case 90: {
            static const char ops[] = "+-*/%^";
            std::string op(1, ops[rule - 85]);
            void_check(V(-2).i, V(0).i, op.c_str());
            generate(op);
            val.i = (V(-2).i | V(0).i) & ~EX_PAREN;
            break;
        }
        case 91:
            if (V(0).i & EX_VOID) yyerror("void expression with unary -");
            generate("n");
            val.i = V(0).i & ~EX_PAREN;
            break;
        case 92:
            val.i = EX_REG;
            load(V(0).i);
            break;
        case 93: {
            const std::string& s = V(0).s;
            val.i = EX_REG;
            if (s == "0")
                generate("0");
            else if (s == "1")
                generate("1");
            else {
                generate("K");
                generate(s);
                generate(":");
            }
            break;
        }
        case 94:
            if (V(-1).i & EX_VOID) yyerror("void expression in parenthesis");
            val.i = V(-1).i | EX_REG | EX_PAREN;
            break;
        case 95: {
            int fn = lookup(V(-3).s, FUNCT);
            val.i = func(fn).is_void ? EX_VOID : EX_REG;
            if (!V(-1).a.empty())
                generate("C" + num(fn) + "," + call_str(V(-1).a) + ":");
            else
                generate("C" + num(fn) + ":");
            break;
        }
        case 96: {
            val.i = EX_REG;
            int v = V(0).i;
            bool plus = V(-1).c == '+';
            if (v < 0)
                generate(std::string(plus ? "DA" : "DM") + num(-v) + ":L" + num(-v) + ":");
            else
                generate(std::string(plus ? "i" : "d") + num(v) + ":l" + num(v) + ":");
            break;
        }
        case 97: {
            val.i = EX_REG;
            int v = V(-1).i;
            bool plus = V(0).c == '+';
            if (v < 0) {
                generate("DL" + num(-v) + ":x");
                generate(std::string(plus ? "A" : "M") + num(-v) + ":");
            } else {
                generate("l" + num(v) + ":");
                generate(std::string(plus ? "i" : "d") + num(v) + ":");
            }
            break;
        }
        case 98:
            if (V(-1).i & EX_VOID) yyerror("void expression in length()");
            generate("cL");
            val.i = EX_REG;
            break;
        case 99:
            if (V(-1).i & EX_VOID) yyerror("void expression in sqrt()");
            generate("cR");
            val.i = EX_REG;
            break;
        case 100:
            if (V(-1).i & EX_VOID) yyerror("void expression in scale()");
            generate("cS");
            val.i = EX_REG;
            break;
        case 101:
            ct_warn("read function");
            generate("cI");
            val.i = EX_REG;
            break;
        case 102:
            ct_warn("random function");
            generate("cX");
            val.i = EX_REG;
            break;
        case 103: val.i = lookup(V(0).s, SIMPLE); break;
        case 104:
            if (V(-1).i & EX_VOID) yyerror("void expression as subscript");
            if (V(-1).i & EX_COMP) ct_warn("comparison in subscript");
            val.i = lookup(V(-3).s, ARRAY);
            break;
        case 105: val.i = 0; break;
        case 106: val.i = 1; break;
        case 107: val.i = 2; break;
        case 108:
            val.i = 3;
            ct_warn("History variable");
            break;
        case 109:
            val.i = 4;
            ct_warn("Last variable");
            break;
        case 110: ct_warn("End of line required"); break;
        case 112: ct_warn("Too many end of lines"); break;
        default: break;
    }
}

void Bc::store_var(int v) {
    if (ex_stack.empty()) return;
    const Num& top = ex_stack.back();
    if (v > 3) {
        get_var(v) = top;
        return;
    }
    bool toobig = false;
    long long temp = 0;
    if (top.neg) {
        switch (v) {
            case 0: rt_warn("negative ibase, set to 2"); temp = 2; break;
            case 1: rt_warn("negative obase, set to 2"); temp = 2; break;
            case 2: rt_warn("negative scale, set to 0"); temp = 0; break;
            case 3: temp = -1; break;
        }
    } else {
        temp = num2long(top);
        if (!is_zero(top) && temp == 0) toobig = true;
    }
    switch (v) {
        case 0:
            if (temp < 2 && !toobig) {
                i_base = 2;
                rt_warn("ibase too small, set to 2");
            } else if (temp > 16 || toobig) {
                if (std_only) {
                    i_base = 16;
                    rt_warn("ibase too large, set to 16");
                } else if (temp > 36 || toobig) {
                    i_base = 36;
                    rt_warn("ibase too large, set to 36");
                } else {
                    if (temp >= 16 && warn_not_std) rt_warn("ibase larger than 16 is non-standard");
                    i_base = (int)temp;
                }
            } else {
                i_base = (int)temp;
            }
            break;
        case 1:
            if (temp < 2 && !toobig) {
                o_base = 2;
                rt_warn("obase too small, set to 2");
            } else if (temp > kBaseMax || toobig) {
                o_base = kBaseMax;
                rt_warn("obase too large, set to " + std::to_string(kBaseMax));
            } else {
                o_base = (int)temp;
            }
            break;
        case 2:
            if (temp > kScaleMax || toobig) {
                scale = kScaleMax;
                rt_warn("scale too large, set to " + std::to_string(kScaleMax));
            } else {
                scale = (int)temp;
            }
            break;
        case 3:
            if (toobig) {
                n_history = -1;
                rt_warn("history too large, set to unlimited");
            } else {
                n_history = (int)temp;
            }
            break;
    }
}

void Bc::load_var(int v) {
    switch (v) {
        case 0: push_copy(int2num(i_base)); break;
        case 1: push_copy(int2num(o_base)); break;
        case 2: push_copy(int2num(scale)); break;
        case 3: push_copy(int2num(n_history)); break;
        default: {
            auto& st = var(v);
            push_copy(st.empty() ? Num() : st.back());
        }
    }
}

void Bc::decr_var(int v) {
    switch (v) {
        case 0:
            if (i_base > 2) i_base--; else rt_warn("ibase too small in --");
            break;
        case 1:
            if (o_base > 2) o_base--; else rt_warn("obase too small in --");
            break;
        case 2:
            if (scale > 0) scale--; else rt_warn("scale can not be negative in -- ");
            break;
        case 3:
            n_history--;
            if (n_history < 0) {
                n_history = -1;
                rt_warn("history is negative, set to unlimited");
            }
            break;
        default: {
            Num& n = get_var(v);
            n = sub(n, num_one(), 0);
        }
    }
}

void Bc::incr_var(int v) {
    switch (v) {
        case 0:
            if (i_base < 16) i_base++; else rt_warn("ibase too big in ++");
            break;
        case 1:
            if (o_base < kBaseMax) o_base++; else rt_warn("obase too big in ++");
            break;
        case 2:
            if (scale < kScaleMax) scale++; else rt_warn("Scale too big in ++");
            break;
        case 3:
            n_history++;
            if (n_history <= 0) {
                n_history = -1;
                rt_warn("history set to unlimited");
            }
            break;
        default: {
            Num& n = get_var(v);
            n = add(n, num_one(), 0);
        }
    }
}

void Bc::process_params(PC& p, int f) {
    const ArgList params = functions[(size_t)f].params;
    size_t k = 0;
    int ch;
    while ((ch = byte(p)) != ':') {
        if (k >= params.size()) {
            rt_error("Parameter number mismatch");
            return;
        }
        const Arg& a = params[k];
        if (ch == '0' && a.name > 0) {
            var(a.name).push_back(ex_stack.empty() ? Num() : ex_stack.back());
        } else if (ch == '1' && a.name < 0) {
            long ix = ex_stack.empty() ? 0 : (long)num2long(ex_stack.back());
            get_array_num(ix, 0);
            auto_var(a.name);
            long ix1 = -a.name;
            auto& src_st = arr(ix);
            ArrayVar src = ix == ix1 ? src_st[src_st.size() - 2] : src_st.back();
            ArrayVar& dest = arr(ix1).back();
            if (a.is_var) {
                dest.param = true;
                dest.value = src.value;
            } else {
                dest.param = false;
                dest.value = std::make_shared<ArrayData>(*src.value);
            }
        } else {
            if (a.name < 0) {
                rt_error("Parameter type mismatch parameter " + a_names[-a.name] + ".");
            } else {
                // GNU looks the name up one place off.
                auto it = v_names.find(a.name);
                rt_error("Parameter type mismatch, parameter " + (it == v_names.end() ? std::string("(null)") : it->second) + ".");
            }
            // GNU then walks off the end of its list: it reads on to the
            // ':' and reports a count mismatch (or crashes, with more).
            pop();
            while (byte(p) != ':') {}
            rt_error("Parameter number mismatch");
            return;
        }
        pop();
        k++;
    }
    if (k < params.size()) rt_error("Parameter number mismatch");
}

// read()'s characters: digits 0-35, '.', '+', '-', ':' for others, '~' for
// blanks. At the end of the input GNU waits forever; this reads a blank and
// then stops.
int Bc::input_char() {
    const std::string& in = c_.has_in ? *c_.in : std::string();
    auto get = [&]() -> int { return read_pos < in.size() ? (unsigned char)in[read_pos++] : EOF; };
    int ch = get();
    if (ch == '\\') {
        ch = get();
        if (ch == '\n') {
            ch = get();
            out_col = 0;
        }
    }
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'A' && ch <= 'Z') return ch + 10 - 'A';
    if (ch >= 'a' && ch <= 'z') return ch + 10 - 'a';
    if (ch == '.' || ch == '+' || ch == '-') return ch;
    if (ch == '~') return ':';
    if (ch == EOF) return -1;
    if (ch <= ' ') return '~';
    return ':';
}

void Bc::push_constant(bool from_program, int conv_base) {
    auto in_char = [&]() -> int {
        if (from_program) return byte(pc);
        int k = input_char();
        return k == -1 ? ':' : k;
    };
    Num build, temp, result;
    Num mult = int2num(conv_base);
    bool negative = false;
    int in_ch = in_char();
    if (!from_program) {
        // Blanks before the number; the end of the input ends it.
        for (;;) {
            if (in_ch == '~') { in_ch = in_char(); continue; }
            break;
        }
    }
    if (in_ch == '+') {
        in_ch = in_char();
    } else if (in_ch == '-') {
        negative = true;
        in_ch = in_char();
    }
    if (in_ch < 36) {
        int first_ch = in_ch;
        in_ch = in_char();
        if (in_ch < 36 && first_ch >= conv_base) first_ch = conv_base - 1;
        build = int2num(first_ch);
    }
    while (in_ch < 36) {
        if (in_ch >= conv_base) in_ch = conv_base - 1;
        result = multiply(build, mult, 0);
        temp = int2num(in_ch);
        build = add(result, temp, 0);
        in_ch = in_char();
    }
    if (in_ch == '.') {
        in_ch = in_char();
        if (in_ch >= conv_base) in_ch = conv_base - 1;
        Num divisor = num_one();
        result = Num();
        int digits = 0;
        while (in_ch < 36) {
            result = multiply(result, mult, 0);
            temp = int2num(in_ch);
            result = add(result, temp, 0);
            divisor = multiply(divisor, mult, 0);
            digits++;
            in_ch = in_char();
            if (in_ch < 36 && in_ch >= conv_base) in_ch = conv_base - 1;
        }
        divide(result, divisor, result, digits);
        build = add(build, result, 0);
    }
    if (negative) build = sub(Num(), build, 0);
    push_copy(build);
}

void Bc::push_b10_const(PC& p) {
    PC look = p;
    int kdigits = 0, kscale = 0;
    unsigned char inchar = byte(look);
    while (inchar != '.' && inchar != ':') {
        kdigits++;
        inchar = byte(look);
    }
    if (inchar == '.') {
        inchar = byte(look);
        while (inchar != ':') {
            kscale++;
            inchar = byte(look);
        }
    }
    inchar = byte(p);
    if (kdigits == 1 && kscale == 0) {
        if (inchar == 0 || inchar == 1 || inchar > 9) {
            push_copy(int2num(inchar));
            byte(p);
            return;
        }
    }
    Num build;
    size_t k = 0;
    if (kdigits == 0) {
        build = new_num(1, kscale);
        build.d[k++] = 0;
    } else {
        build = new_num(kdigits, kscale);
    }
    while (inchar != ':') {
        if (inchar != '.') build.d[k++] = inchar > 9 ? 9 : inchar;
        inchar = byte(p);
    }
    push_copy(build);
}

void Bc::execute() {
    pc = PC();
    runtime_error = false;
    long steps = 0;
    while (pc.addr < functions[(size_t)pc.func].body.size() && !runtime_error) {
        if ((++steps & 4095) == 0 && !c_.alive()) {
            interrupted = true;
            break;
        }
        unsigned char inst = byte(pc);
        switch (inst) {
            case 'A': incr_decr_array(read_name(pc), true); break;
            case 'B':
            case 'Z':
            case 'J': {
                if (inst != 'J') {
                    if (!check_stack(1)) break;
                    c_code = !is_zero(ex_stack.back());
                    pop();
                }
                unsigned long label = byte(pc);
                label += (unsigned long)byte(pc) << 8;
                if (inst == 'J' || (inst == 'B' && c_code) || (inst == 'Z' && !c_code)) {
                    Function& fn = functions[(size_t)pc.func];
                    if (label < fn.labels.size())
                        pc.addr = fn.labels[label];
                    else
                        rt_error("Internal error.");
                }
                break;
            }
            case 'C': {
                int f = read_name(pc);
                if (f >= (int)functions.size() || !functions[(size_t)f].defined) {
                    rt_error("Function " + fname(f) + " not defined.");
                    break;
                }
                process_params(pc, f);
                for (auto& a : functions[(size_t)f].autos) auto_var(a.name);
                fpush(pc.func);
                fpush((long)pc.addr);
                fpush(i_base);
                pc.func = f;
                pc.addr = 0;
                break;
            }
            case 'D':
                if (check_stack(1)) push_copy(Num(ex_stack.back()));
                break;
            case 'K': {
                int const_base = pc.func == 0 ? i_base : (int)(fn_stack.empty() ? 10 : fn_stack.back());
                if (const_base == 10)
                    push_b10_const(pc);
                else
                    push_constant(true, const_base);
                break;
            }
            case 'L': load_array(read_name(pc)); break;
            case 'M': incr_decr_array(read_name(pc), false); break;
            case 'O': {
                unsigned char ch;
                while ((ch = byte(pc)) != '"') {
                    if (ch != '\\') {
                        out_schar(ch);
                        continue;
                    }
                    ch = byte(pc);
                    if (ch == '"') break;
                    switch (ch) {
                        case 'a': out_schar(007); break;
                        case 'b': out_schar('\b'); break;
                        case 'f': out_schar('\f'); break;
                        case 'n': out_schar('\n'); break;
                        case 'q': out_schar('"'); break;
                        case 'r': out_schar('\r'); break;
                        case 't': out_schar('\t'); break;
                        case '\\': out_schar('\\'); break;
                        default: break;
                    }
                }
                break;
            }
            case 'R':
                if (pc.func != 0) {
                    pop_vars(functions[(size_t)pc.func].autos);
                    pop_vars(functions[(size_t)pc.func].params);
                    fpop();
                    pc.addr = (unsigned long)fpop();
                    pc.func = (int)fpop();
                } else {
                    rt_error("Return from main program.");
                }
                break;
            case 'S': store_array(read_name(pc)); break;
            case 'T':
                if (check_stack(1)) {
                    c_code = is_zero(ex_stack.back());
                    assign(c_code);
                }
                break;
            case 'W':
            case 'P':
                if (!check_stack(1)) break;
                print_num(ex_stack.back());
                if (inst == 'W') out_char('\n');
                store_var(4);
                pop();
                break;
            case 'c': {
                unsigned char which = byte(pc);
                if (which != 'I' && which != 'X' && !check_stack(1)) break;
                switch (which) {
                    case 'L': {
                        Num& n = ex_stack.back();
                        if (n.len == 1 && n.scale != 0 && n.d[0] == 0)
                            n = int2num(n.scale);
                        else
                            n = int2num(n.len + n.scale);
                        break;
                    }
                    case 'S': ex_stack.back() = int2num(ex_stack.back().scale); break;
                    case 'R':
                        if (!square_root(ex_stack.back(), scale)) rt_error("Square root of a negative number");
                        break;
                    case 'I': push_constant(false, i_base); break;
                    case 'X': push_copy(int2num(random_next())); break;
                }
                break;
            }
            case 'd': decr_var(read_name(pc)); break;
            case 'h': throw Exit{0};
            case 'i': incr_var(read_name(pc)); break;
            case 'l': load_var(read_name(pc)); break;
            case 'n':
                if (check_stack(1)) ex_stack.back() = sub(Num(), ex_stack.back(), 0);
                break;
            case 'p': pop(); break;
            case 's': store_var(read_name(pc)); break;
            case 'w': {
                unsigned char ch;
                while ((ch = byte(pc)) != '"') out_schar(ch);
                break;
            }
            case 'x':
                if (check_stack(2)) std::swap(ex_stack[ex_stack.size() - 1], ex_stack[ex_stack.size() - 2]);
                break;
            case '0': push_copy(Num()); break;
            case '1': push_copy(num_one()); break;
            case '!':
                if (check_stack(1)) {
                    c_code = is_zero(ex_stack.back());
                    assign(c_code);
                }
                break;
            case '&':
            case '|':
                if (check_stack(2)) {
                    bool a = !is_zero(ex_stack[ex_stack.size() - 2]), b = !is_zero(ex_stack.back());
                    c_code = inst == '&' ? (a && b) : (a || b);
                    pop();
                    assign(c_code);
                }
                break;
            case '+':
            case '-':
                if (check_stack(2)) {
                    Num r = inst == '+' ? add(ex_stack[ex_stack.size() - 2], ex_stack.back(), 0)
                                        : sub(ex_stack[ex_stack.size() - 2], ex_stack.back(), 0);
                    pop();
                    ex_stack.back() = r;
                }
                break;
            case '*':
                if (check_stack(2)) {
                    Num r = multiply(ex_stack[ex_stack.size() - 2], ex_stack.back(), scale);
                    pop();
                    ex_stack.back() = r;
                }
                break;
            case '/':
                if (check_stack(2)) {
                    Num r;
                    if (divide(ex_stack[ex_stack.size() - 2], ex_stack.back(), r, scale)) {
                        pop();
                        ex_stack.back() = r;
                    } else {
                        rt_error("Divide by zero");
                    }
                }
                break;
            case '%':
                if (check_stack(2)) {
                    if (is_zero(ex_stack.back())) {
                        rt_error("Modulo by zero");
                    } else {
                        Num r;
                        modulo(ex_stack[ex_stack.size() - 2], ex_stack.back(), r, scale);
                        pop();
                        ex_stack.back() = r;
                    }
                }
                break;
            case '^':
                if (check_stack(2)) {
                    const Num& base = ex_stack[ex_stack.size() - 2];
                    const Num& expo = ex_stack.back();
                    Num r = raise(base, expo, scale, *this);
                    if (is_zero(base) && expo.neg) rt_error("divide by zero");
                    pop();
                    ex_stack.back() = r;
                }
                break;
            case '=': case '#': case '<': case '{': case '>': case '}':
                if (check_stack(2)) {
                    int cmp = compare(ex_stack[ex_stack.size() - 2], ex_stack.back());
                    switch (inst) {
                        case '=': c_code = cmp == 0; break;
                        case '#': c_code = cmp != 0; break;
                        case '<': c_code = cmp == -1; break;
                        case '{': c_code = cmp <= 0; break;
                        case '>': c_code = cmp == 1; break;
                        default: c_code = cmp >= 0; break;
                    }
                    pop();
                    assign(c_code);
                }
                break;
            default: {
                std::string m = "bad instruction: inst=";
                m.push_back((char)inst);
                rt_error(m);
            }
        }
    }
    while (pc.func != 0) {
        pop_vars(functions[(size_t)pc.func].autos);
        pop_vars(functions[(size_t)pc.func].params);
        fpop();
        pc.addr = (unsigned long)fpop();
        pc.func = (int)fpop();
    }
    ex_stack.clear();
    if (interrupted) throw Exit{130};
}

int Bc::main(const std::vector<std::string>& args) {
    auto env = [&](const char* n, std::string& v) {
        auto it = c_.sh->vars.find(n);
        if (it == c_.sh->vars.end()) return false;
        v = it->second;
        return true;
    };
    const std::string prog = args.empty() ? "bc" : args[0];
    auto usage = [&]() {
        put("usage: " + prog + " [options] [file ...]\n"
            "  -h  --help         print this usage and exit\n"
            "  -i  --interactive  force interactive mode\n"
            "  -l  --mathlib      use the predefined math routines\n"
            "  -q  --quiet        don't print initial banner\n"
            "  -s  --standard     non-standard bc constructs are errors\n"
            "  -w  --warn         warn about non-standard bc constructs\n"
            "  -v  --version      print version information and exit\n");
    };
    std::string posix;
    bool posixly_correct = env("POSIXLY_CORRECT", posix);
    // getopt_long with "chilqswv"; files are kept in order.
    auto parse_args = [&](const std::vector<std::string>& av) -> int {
        static const char* const longs[] = {"compile", "help", "interactive", "mathlib", "quiet", "standard", "version", "warn"};
        static const char shorts[] = "chilqsvw";
        std::vector<std::string> operands;
        bool only_files = false;
        auto apply = [&](char k) -> int {
            switch (k) {
                case 'c': compile_only = true; break;
                case 'h': usage(); return 0;
                case 'i': interactive = true; break;
                case 'l': use_math = true; break;
                case 'q': quiet = true; break;
                case 's': std_only = true; break;
                case 'v': show_version(); return 0;
                case 'w': warn_not_std = true; break;
            }
            return -1;
        };
        for (size_t k = 1; k < av.size(); k++) {
            const std::string& a = av[k];
            if (only_files || a.size() < 2 || a[0] != '-') {
                if (posixly_correct) only_files = true;
                operands.push_back(a);
                continue;
            }
            if (a == "--") {
                only_files = true;
                continue;
            }
            if (a[1] == '-') {
                std::string name = a.substr(2), value;
                bool has_value = false;
                size_t eq = name.find('=');
                if (eq != std::string::npos) {
                    value = name.substr(eq + 1);
                    name.resize(eq);
                    has_value = true;
                }
                int found = -1;
                for (int j = 0; j < 8; j++) {
                    if (name == longs[j]) { found = j; break; }
                    if (strncmp(longs[j], name.c_str(), name.size()) == 0) found = found == -1 ? j : -2;
                }
                if (found < 0) {
                    err(prog + ": unrecognized option '" + a + "'\n");
                    usage();
                    return 1;
                }
                if (has_value) {
                    err(prog + ": option '--" + longs[found] + "' doesn't allow an argument\n");
                    usage();
                    return 1;
                }
                int r = apply(shorts[found]);
                if (r >= 0) return r;
                continue;
            }
            for (size_t j = 1; j < a.size(); j++) {
                if (!strchr("chilqswv", a[j])) {
                    err(prog + ": invalid option -- '" + std::string(1, a[j]) + "'\n");
                    usage();
                    return 1;
                }
                int r = apply(a[j]);
                if (r >= 0) return r;
            }
        }
        file_names.insert(file_names.end(), operands.begin(), operands.end());
        return -1;
    };
    try {
        std::string ev;
        if (env("BC_ENV_ARGS", ev)) {
            std::vector<std::string> av{"BC_ENV_ARGS"};
            size_t k = 0;
            while (k < ev.size()) {
                if (ev[k] == ' ') { k++; continue; }
                size_t e = ev.find(' ', k);
                if (e == std::string::npos) e = ev.size();
                av.push_back(ev.substr(k, e - k));
                k = e;
            }
            int r = parse_args(av);
            if (r >= 0) return r;
        }
        int r = parse_args(args);
        if (r >= 0) return r;
        if (posixly_correct) std_only = true;
        if (env("BC_LINE_LENGTH", ev)) {
            line_size = atoi(ev.c_str());
            if (line_size < 3 && line_size != 0) line_size = 70;
        }
        functions.resize(1);
        f_names[0] = "(main)";
        variables.resize(32);
        arrays.resize(32);
        seed_random();
        init_load();
        init_gen();
        is_std_in = false;
        first_file = true;
        open_new_file();
        parse();
        if (compile_only) put("\n");
        return 0;
    } catch (const Exit& e) {
        return e.code;
    }
}


// ---------------------------------------------------------------------------
// dc, as GNU dc 1.4.1 does it (the dc of GNU bc 1.07.1, as Debian and
// Ubuntu ship it, ~/.dcrc included): its commands, registers with their
// stacks and arrays, strings and macros with tail calls, q and Q, `?`, `!`,
// -e and -f, GNU's messages and its line wrapping (DC_LINE_LENGTH). The
// numbers are bc's.

// bc_raisemod: base^expo % mod, as dc's | wants it. False when mod is zero
// or expo negative.
bool raisemod(const Num& base, const Num& expo, const Num& mod, Num& result, int scale, Reporter& rep) {
    if (is_zero(mod)) return false;
    if (expo.neg) return false;
    Num power = base, exponent = expo, temp = num_one(), parity;
    if (base.scale != 0) rep.rt_warn("non-zero scale in base");
    if (exponent.scale != 0) {
        rep.rt_warn("non-zero scale in exponent");
        Num t;
        divide(exponent, num_one(), t, 0);
        exponent = t;
    }
    if (mod.scale != 0) rep.rt_warn("non-zero scale in modulus");
    int rscale = std::max(scale, base.scale);
    const Num two = int2num(2);
    while (!is_zero(exponent)) {
        Num q;
        divmod(exponent, two, &q, parity, 0);
        exponent = q;
        if (!is_zero(parity)) {
            temp = multiply(temp, power, rscale);
            Num t;
            modulo(temp, mod, t, scale);
            temp = t;
        }
        power = multiply(power, power, rscale);
        Num t;
        modulo(power, mod, t, scale);
        power = t;
    }
    result = temp;
    return true;
}

class Dc : public Reporter {
public:
    explicit Dc(Cmd& c) : c_(c) {}
    int main(const std::vector<std::string>& args);

    // number.c's warnings, as dc prints them (no program name).
    void rt_warn(const std::string& m) override { err_raw("Runtime warning: " + m + "\n"); }
    void rt_error(const std::string& m) override { err_raw("Runtime error: " + m + "\n"); }

private:
    enum Type { UNINIT, NUMBER, STRING };
    struct Val {
        Type type = UNINIT;
        Num n;
        std::shared_ptr<const std::string> s;
    };
    // A register is a stack of these; each level has its own array.
    struct Node {
        Val value;
        std::map<int, Val> array;
    };
    // A FILE*: the text, where reading is, and what ungetc() gave back.
    struct Stream {
        const std::string* data = nullptr;
        size_t pos = 0;
        std::string back;
        bool is_stdin = false;
        int getc() {
            if (!back.empty()) {
                int ch = (unsigned char)back.back();
                back.pop_back();
                return ch;
            }
            if (!data || pos >= data->size()) return EOF;
            return (unsigned char)(*data)[pos++];
        }
        void ungetc(int ch) {
            if (ch != EOF) back.push_back((char)ch);
        }
    };
    enum Status { OKAY, EATONE, EVALREG, EVALTOS, QUIT, INT, STR, SYSTEM, COMMENT, NEGCMP, EOF_ERROR, FAIL };
    struct Exit {
        int code;
    };
    // Past this many values (or nested macros) dc gives up, as it would
    // when malloc fails: a runaway macro must not take all the memory.
    static constexpr size_t kMaxItems = 1u << 20;

    Cmd& c_;
    std::string prog = "dc";
    int ibase = 10, obase = 10, scale = 0;
    int unwind_depth = 0;
    bool unwind_noexit = false;
    int stdin_lookahead = EOF;
    int input_pushback = EOF;
    std::vector<Val> stack;
    std::vector<Node> regs[256];
    Stream in;          // stdin
    std::string empty;
    std::string pend;   // stdout not flushed yet
    int out_col = 0, line_max = -1;
    long steps = 0;

    // ── Output ──
    // stdout is buffered, as with a real dc: it reaches the pipe when dc
    // flushes it (after p n f P, at exit) or when the buffer is full.
    void out(const std::string& s) {
        pend += s;
        if (c_.tty) {
            size_t nl = pend.rfind('\n');
            if (nl != std::string::npos) {
                c_.out += pend.substr(0, nl + 1);
                pend.erase(0, nl + 1);
                live_out(c_);
            }
        }
        while (pend.size() > 4096) {
            c_.out += pend.substr(0, 4096);
            pend.erase(0, 4096);
            live_out(c_);
        }
    }
    void out(char ch) { out(std::string(1, ch)); }
    void flush() {
        c_.out += pend;
        pend.clear();
        live_out(c_);
    }
    void err_raw(const std::string& s) { c_.sh->errout_msg(s); }
    void err(const std::string& s) { err_raw(prog + ": " + s); }
    std::string env(const char* name, bool& found) {
        auto it = c_.sh->vars.find(name);
        found = it != c_.sh->vars.end();
        return found ? it->second : std::string();
    }
    static std::string oct(int id) {
        if (id == 0) return "0";
        char b[16];
        snprintf(b, sizeof b, "0%o", (unsigned)id);
        return b;
    }
    // dc_show_id: 'a' (0141), or 012 for what can't be shown.
    static std::string show_id(int id, const std::string& suffix) {
        if (id > 32 && id < 127) return std::string("'") + (char)id + "' (" + oct(id) + ")" + suffix;
        return oct(id) + suffix;
    }
    void tick() {
        if ((++steps & 4095) == 0 && !c_.alive()) throw Exit{130};
    }

    // ── Values ──
    static Val num_val(Num n) {
        Val v;
        v.type = NUMBER;
        v.n = std::move(n);
        return v;
    }
    static Val int_val(int i) { return num_val(int2num(i)); }
    static Val str_val(std::string s) {
        Val v;
        v.type = STRING;
        v.s = std::make_shared<const std::string>(std::move(s));
        return v;
    }
    int num2int(const Num& v) {
        long long r = num2long(v);
        if (r == 0 && !is_zero(v)) {
            err("value overflows simple integer; punting...\n");
            r = -1;
        }
        return (int)r;
    }
    static int numlen(const Num& n) {
        int i = n.len + n.scale;
        size_t p = 0;
        while (1 < i && n.d[p] == 0) --i, ++p;
        return i;
    }

    // ── The stack ──
    void push(Val v) {
        if (stack.size() >= kMaxItems) {
            err("out of memory\n");
            throw Exit{1};
        }
        stack.push_back(std::move(v));
    }
    bool pop(Val& v) {
        if (stack.empty()) {
            err("stack empty\n");
            return false;
        }
        v = std::move(stack.back());
        stack.pop_back();
        return true;
    }
    bool top(Val& v) {
        if (stack.empty()) {
            err("stack empty\n");
            return false;
        }
        v = stack.back();
        return true;
    }
    bool numbers_on_top(size_t k = 2) {
        if (stack.size() < k) {
            err("stack empty\n");
            return false;
        }
        for (size_t i = 1; i <= k; i++)
            if (stack[stack.size() - i].type != NUMBER) {
                err("non-numeric value\n");
                return false;
            }
        return true;
    }
    template <class Op>
    void binop(Op op) {
        if (!numbers_on_top()) return;
        Val b, a;
        pop(b);
        pop(a);
        Num r;
        if (op(a.n, b.n, r)) {
            push(num_val(std::move(r)));
        } else {
            push(std::move(a));
            push(std::move(b));
        }
    }
    int cmpop() {
        if (!numbers_on_top()) return 0;
        Val b, a;
        pop(b);
        pop(a);
        return compare(b.n, a.n);
    }
    void rotate(int n) {
        long absn = n < 0 ? -(long)n : n;
        if (stack.empty() || absn < 2) return;
        size_t k = std::min((size_t)absn, stack.size());
        if (k < 2) return;
        size_t at = stack.size() - k;
        if (n > 0) {
            Val v = std::move(stack[at]);
            stack.erase(stack.begin() + (long)at);
            stack.push_back(std::move(v));
        } else {
            Val v = std::move(stack.back());
            stack.pop_back();
            stack.insert(stack.begin() + (long)at, std::move(v));
        }
    }

    // ── Registers ──
    bool register_get(int id, Val& v) {
        auto& r = regs[id & 255];
        if (r.empty()) {
            v = int_val(0);
        } else if (r.back().value.type == UNINIT) {
            err("BUG: register " + show_id(id & 255, " exists but is uninitialized?\n"));
            return false;
        } else {
            v = r.back().value;
        }
        return true;
    }
    void register_set(int id, Val v) {
        auto& r = regs[id & 255];
        if (r.empty()) r.emplace_back();
        r.back().value = std::move(v);
    }
    void register_push(int id, Val v) {
        auto& r = regs[id & 255];
        if (r.size() >= kMaxItems) {
            err("out of memory\n");
            throw Exit{1};
        }
        r.emplace_back();
        r.back().value = std::move(v);
    }
    bool register_pop(int id, Val& v) {
        auto& r = regs[id & 255];
        if (r.empty() || r.back().value.type == UNINIT) {
            err("stack register " + show_id(id & 255, " is empty\n"));
            return false;
        }
        v = std::move(r.back().value);
        r.pop_back();
        return true;
    }
    void array_set(int id, int index, Val v) {
        auto& r = regs[id & 255];
        if (r.empty()) r.emplace_back();
        r.back().array[index] = std::move(v);
    }
    Val array_get(int id, int index) {
        auto& r = regs[id & 255];
        if (!r.empty()) {
            auto it = r.back().array.find(index);
            if (it != r.back().array.end()) return it->second;
        }
        return int_val(0);
    }

    // ── Printing ──
    void out_char(char ch) {
        if (line_max < 0) set_line_max();
        if (++out_col >= line_max && line_max != 0) {
            out("\\\n");
            out_col = 1;
        }
        out(ch);
    }
    void set_line_max() {
        line_max = 70;
        bool found;
        std::string v = env("DC_LINE_LENGTH", found);
        if (!found) return;
        // strtol(v, &end, 0), then only spaces may follow.
        errno = 0;
        char* end = nullptr;
        long n = strtol(v.c_str(), &end, 0);
        while (*end && isspace((unsigned char)*end)) end++;
        line_max = (int)n;
        if (*end || errno || line_max != n || line_max < 0 || line_max == 1) line_max = 70;
    }
    void print(const Val& v, bool newline) {
        if (v.type == NUMBER) {
            out_col = 0;
            auto emit = [&](char ch) { out_char(ch); };
            out_num(v.n, obase, emit, false);
        } else {
            out(*v.s);
        }
        if (newline) out('\n');
        flush();
    }
    // P of a number: the integer part, in base 256, as bytes.
    void dump_num(const Num& n) {
        Num value;
        divide(n, num_one(), value, 0);
        value.neg = false;
        const Num base = int2num(256);
        std::string bytes;
        do {
            Num q, digit;
            divmod(value, base, &q, digit, 0);
            value = q;
            bytes.push_back((char)num2long(digit));
        } while (!is_zero(value));
        std::reverse(bytes.begin(), bytes.end());
        out(bytes);
    }

    // ── Input ──
    template <class In>
    Num getnum(In input, int* readahead) {
        Num result, build, tmp, divisor;
        const Num base = int2num(ibase);
        int negative = 0, digit, c = input();
        auto space = [](int ch) { return ch == ' ' || (ch >= '\t' && ch <= '\r'); };
        while (space(c)) c = input();
        if (c == '_' || c == '-') {
            negative = c;
            c = input();
        } else if (c == '+') {
            c = input();
        }
        while (space(c)) c = input();
        for (;;) {
            if (c >= '0' && c <= '9')
                digit = c - '0';
            else if ('A' <= c && c <= 'F')
                digit = 10 + c - 'A';
            else
                break;
            c = input();
            tmp = int2num(digit);
            result = multiply(result, base, 0);
            result = add(result, tmp, 0);
        }
        if (c == '.') {
            divisor = num_one();
            build = Num();
            int decimal = 0;
            for (;;) {
                c = input();
                if (c >= '0' && c <= '9')
                    digit = c - '0';
                else if ('A' <= c && c <= 'F')
                    digit = 10 + c - 'A';
                else
                    break;
                tmp = int2num(digit);
                build = multiply(build, base, 0);
                build = add(build, tmp, 0);
                divisor = multiply(divisor, base, 0);
                ++decimal;
            }
            Num q;
            divide(build, divisor, q, decimal);
            result = add(result, q, 0);
        }
        if (negative) result = sub(Num(), result, 0);
        if (readahead) *readahead = c;
        return result;
    }
    // dc_readstring: up to the rdelim that matches (the first ldelim is
    // already read), or to ldelim when both are the same.
    static std::string readstring(Stream& fp, int ldelim, int rdelim) {
        std::string s;
        int depth = 1;
        for (;;) {
            int c = fp.getc();
            if (c == EOF) break;
            if (c == rdelim && --depth < 1) break;
            if (c == ldelim) ++depth;
            s.push_back((char)c);
        }
        return s;
    }
    void system(const std::string& cmd) {
        std::string o;
        c_.sh->subshell(cmd, nullptr, false, o);
        c_.out += o;
        live_out(c_);
    }

    Status func(int c, int peekc, int negcmp);
    int evalstr(Val& string);
    int evalfile(Stream& fp);
    int eval_cmdline(const std::string& s);
    void try_file(const std::string& name);
    void try_rcfile();
    void usage(bool to_err);
};

Dc::Status Dc::func(int c, int peekc, int negcmp) {
    Val datum;
    int tmpint;
    switch (c) {
        case '_': case '.':
        case '0': case '1': case '2': case '3': case '4':
        case '5': case '6': case '7': case '8': case '9':
        case 'A': case 'B': case 'C': case 'D': case 'E': case 'F':
            return INT;
        case ' ': case '\t': case '\n':
            break;
        case '+':
            binop([&](const Num& a, const Num& b, Num& r) { r = add(a, b, 0); return true; });
            break;
        case '-':
            binop([&](const Num& a, const Num& b, Num& r) { r = sub(a, b, 0); return true; });
            break;
        case '*':
            binop([&](const Num& a, const Num& b, Num& r) { r = multiply(a, b, scale); return true; });
            break;
        case '/':
            binop([&](const Num& a, const Num& b, Num& r) {
                if (divide(a, b, r, scale)) return true;
                err("divide by zero\n");
                return false;
            });
            break;
        case '%':
            binop([&](const Num& a, const Num& b, Num& r) {
                if (modulo(a, b, r, scale)) return true;
                err("remainder by zero\n");
                return false;
            });
            break;
        case '~': {
            if (!numbers_on_top()) break;
            Val b, a;
            pop(b);
            pop(a);
            Num q, r;
            if (divmod(a.n, b.n, &q, r, scale)) {
                push(num_val(std::move(q)));
                push(num_val(std::move(r)));
            } else {
                err("divide by zero\n");
                push(std::move(a));
                push(std::move(b));
            }
            break;
        }
        case '|': {
            if (!numbers_on_top(3)) break;
            Val m, e, b;
            pop(m);
            pop(e);
            pop(b);
            Num r;
            if (raisemod(b.n, e.n, m.n, r, scale, *this)) {
                push(num_val(std::move(r)));
            } else {
                if (is_zero(m.n)) err("remainder by zero\n");
                push(std::move(b));
                push(std::move(e));
                push(std::move(m));
            }
            break;
        }
        case '^':
            binop([&](const Num& a, const Num& b, Num& r) { r = raise(a, b, scale, *this); return true; });
            break;
        case '<':
            if (peekc == EOF) return EOF_ERROR;
            if ((cmpop() < 0) == (negcmp == 0)) return EVALREG;
            return EATONE;
        case '=':
            if (peekc == EOF) return EOF_ERROR;
            if ((cmpop() == 0) == (negcmp == 0)) return EVALREG;
            return EATONE;
        case '>':
            if (peekc == EOF) return EOF_ERROR;
            if ((cmpop() > 0) == (negcmp == 0)) return EVALREG;
            return EATONE;
        case '?':
            if (stdin_lookahead != EOF) {
                in.ungetc(stdin_lookahead);
                stdin_lookahead = EOF;
            }
            push(str_val(readstring(in, '\n', '\n')));
            return EVALTOS;
        case '[':
            return STR;
        case '!':
            if (peekc == '<' || peekc == '=' || peekc == '>') return NEGCMP;
            return SYSTEM;
        case '#':
            return COMMENT;
        case 'a':
            if (pop(datum)) {
                char ch;
                if (datum.type == NUMBER)
                    ch = (char)num2int(datum.n);
                else
                    ch = datum.s->empty() ? '\0' : (*datum.s)[0];
                push(str_val(std::string(1, ch)));
            }
            break;
        case 'c':
            stack.clear();
            break;
        case 'd':
            if (top(datum)) push(datum);
            break;
        case 'f':
            for (size_t i = stack.size(); i-- > 0;) print(stack[i], true);
            break;
        case 'i':
            if (pop(datum)) {
                tmpint = 0;
                if (datum.type == NUMBER) tmpint = num2int(datum.n);
                if (2 <= tmpint && tmpint <= 16)
                    ibase = tmpint;
                else
                    err("input base must be a number between 2 and 16 (inclusive)\n");
            }
            break;
        case 'k':
            if (pop(datum)) {
                tmpint = -1;
                if (datum.type == NUMBER) tmpint = num2int(datum.n);
                if (!(tmpint >= 0))
                    err("scale must be a nonnegative number\n");
                else
                    scale = tmpint;
            }
            break;
        case 'l':
            if (peekc == EOF) return EOF_ERROR;
            if (register_get(peekc, datum)) push(std::move(datum));
            return EATONE;
        case 'n':
            if (pop(datum)) print(datum, false);
            break;
        case 'o':
            if (pop(datum)) {
                tmpint = 0;
                if (datum.type == NUMBER) tmpint = num2int(datum.n);
                if (!(tmpint > 1))
                    err("output base must be a number greater than 1\n");
                else
                    obase = tmpint;
            }
            break;
        case 'p':
            if (top(datum)) print(datum, true);
            break;
        case 'q':
            unwind_depth = 1;
            unwind_noexit = false;
            return QUIT;
        case 'r':
            rotate(2);
            break;
        case 's':
            if (peekc == EOF) return EOF_ERROR;
            if (pop(datum)) register_set(peekc, std::move(datum));
            return EATONE;
        case 'v':
            if (pop(datum)) {
                if (datum.type != NUMBER) {
                    err("square root of nonnumeric attempted\n");
                } else {
                    Num t = datum.n;
                    if (square_root(t, scale))
                        push(num_val(std::move(t)));
                    else
                        err("square root of negative number\n");
                }
            }
            break;
        case 'x':
            return EVALTOS;
        case 'z':
            push(int_val((int)stack.size()));
            break;
        case 'I':
            push(int_val(ibase));
            break;
        case 'K':
            push(int_val(scale));
            break;
        case 'L':
            if (peekc == EOF) return EOF_ERROR;
            if (register_pop(peekc, datum)) push(std::move(datum));
            return EATONE;
        case 'O':
            push(int_val(obase));
            break;
        case 'P':
            if (pop(datum)) {
                if (datum.type == NUMBER)
                    dump_num(datum.n);
                else
                    out(*datum.s);
            }
            flush();
            break;
        case 'Q':
            if (pop(datum)) {
                unwind_depth = 0;
                unwind_noexit = true;
                if (datum.type == NUMBER) unwind_depth = num2int(datum.n);
                if (unwind_depth-- > 0) return QUIT;
                unwind_depth = 0;
                err("Q command requires a number >= 1\n");
            }
            break;
        case 'R':
            if (pop(datum)) {
                tmpint = 0;
                if (datum.type == NUMBER) tmpint = num2int(datum.n);
                rotate(tmpint);
            }
            break;
        case 'S':
            if (peekc == EOF) return EOF_ERROR;
            if (pop(datum)) register_push(peekc, std::move(datum));
            return EATONE;
        case 'X':
            if (pop(datum)) {
                tmpint = 0;
                if (datum.type == NUMBER) tmpint = datum.n.scale;
                push(int_val(tmpint));
            }
            break;
        case 'Z':
            if (pop(datum)) push(int_val(datum.type == NUMBER ? numlen(datum.n) : (int)datum.s->size()));
            break;
        case ':':
            if (peekc == EOF) return EOF_ERROR;
            if (pop(datum)) {
                tmpint = -1;
                if (datum.type == NUMBER) tmpint = num2int(datum.n);
                if (pop(datum)) {
                    if (tmpint < 0)
                        err("array index must be a nonnegative integer\n");
                    else
                        array_set(peekc, tmpint, std::move(datum));
                }
            }
            return EATONE;
        case ';':
            if (peekc == EOF) return EOF_ERROR;
            if (pop(datum)) {
                tmpint = -1;
                if (datum.type == NUMBER) tmpint = num2int(datum.n);
                if (tmpint < 0)
                    err("array index must be a nonnegative integer\n");
                else
                    push(array_get(peekc, tmpint));
            }
            return EATONE;
        default:
            // GNU writes the name of the command to stdout.
            err("");
            out(show_id(c, " unimplemented\n"));
            break;
    }
    return OKAY;
}

// GNU's evalstr(). Running a string that is not a tail call recurses there;
// here the strings being run are on a heap stack, so deep macros can't use
// up the C stack.
int Dc::evalstr(Val& string) {
    if (string.type != STRING) {
        err("eval called with non-string argument\n");
        return OKAY;
    }
    struct Frame {
        std::shared_ptr<const std::string> str;
        size_t s = 0;
        int tail_depth = 1;
        int next_negcmp = 0;
    };
    std::vector<Frame> fr;
    fr.push_back({string.s, 0, 1, 0});
    for (;;) {
        int r = OKAY;
        bool ended = false;
        while (!ended) {
            Frame& f = fr.back();
            const std::string& str = *f.str;
            size_t end = str.size();
            if (f.s >= end) {
                ended = true;
                break;
            }
            tick();
            int c = (unsigned char)str[f.s++];
            int peekc = f.s < end ? (unsigned char)str[f.s] : EOF;
            int negcmp = f.next_negcmp;
            f.next_negcmp = 0;
            Val ev;
            bool child = false;
            switch (func(c, peekc, negcmp)) {
                case OKAY:
                    break;
                case EATONE:
                    if (peekc != EOF) ++f.s;
                    break;
                case EVALREG:
                    ++f.s;
                    if (!register_get(peekc, ev)) break;
                    push(std::move(ev));
                    [[fallthrough]];
                case EVALTOS:
                    // Trailing blanks don't stop a tail call.
                    while (f.s < end && (str[f.s] == ' ' || str[f.s] == '\t' || str[f.s] == '\n' || str[f.s] == '#')) {
                        if (str[f.s++] == '#') {
                            size_t nl = str.find('\n', f.s);
                            f.s = nl == std::string::npos ? end : nl + 1;
                        }
                    }
                    if (pop(ev)) {
                        if (ev.type == NUMBER) {
                            push(std::move(ev));
                        } else if (f.s == end) {
                            f.str = ev.s;
                            f.s = 0;
                            ++f.tail_depth;
                        } else {
                            child = true;
                        }
                    }
                    break;
                case QUIT:
                    if (unwind_depth >= f.tail_depth) {
                        unwind_depth -= f.tail_depth;
                        r = QUIT;
                        ended = true;
                        break;
                    }
                    f.tail_depth -= unwind_depth;
                    break;
                case INT: {
                    size_t p = f.s - 1;
                    auto input = [&]() -> int {
                        if (p >= end || str[p] == '\0') return EOF;
                        return (unsigned char)str[p++];
                    };
                    int ra;
                    Num n = getnum(input, &ra);
                    push(num_val(std::move(n)));
                    f.s = p;
                    if (ra != EOF) --f.s;
                    break;
                }
                case STR: {
                    int count = 1;
                    size_t p = f.s;
                    for (; p < end && count > 0; ++p) {
                        if (str[p] == ']')
                            --count;
                        else if (str[p] == '[')
                            ++count;
                    }
                    size_t len = p - f.s;
                    push(str_val(str.substr(f.s, count == 0 ? len - 1 : len)));
                    f.s = p;
                    break;
                }
                case SYSTEM: {
                    // To the newline, or to a NUL (it is a C string there).
                    size_t p = f.s;
                    while (p < end && str[p] != '\n' && str[p] != '\0') p++;
                    std::string cmd = str.substr(f.s, p - f.s);
                    f.s = p < end && str[p] == '\n' ? p + 1 : p;
                    system(cmd);
                    break;
                }
                case COMMENT: {
                    size_t nl = str.find('\n', f.s);
                    f.s = nl == std::string::npos ? end : nl + 1;
                    break;
                }
                case NEGCMP:
                    f.next_negcmp = 1;
                    break;
                case EOF_ERROR:
                    err("unexpected EOS\n");
                    ended = true;
                    break;
                default:
                    break;
            }
            if (child) {
                if (fr.size() >= kMaxItems) {
                    err("out of memory\n");
                    throw Exit{1};
                }
                fr.push_back({ev.s, 0, 1, 0});
            }
        }
        // The string on top is done, with r. Its caller was running it
        // with x (or a register), not as a tail call.
        for (;;) {
            fr.pop_back();
            if (fr.empty()) return r;
            if (r != QUIT) break;
            if (unwind_depth > 0) {
                --unwind_depth;
                r = QUIT;
            } else {
                r = OKAY;
            }
        }
    }
}

int Dc::evalfile(Stream& fp) {
    int c, peekc, negcmp, next_negcmp = 0;
    Val datum;
    stdin_lookahead = EOF;
    for (c = fp.getc(); c != EOF; c = peekc) {
        tick();
        peekc = fp.getc();
        if (fp.is_stdin) stdin_lookahead = peekc;
        negcmp = next_negcmp;
        next_negcmp = 0;
        switch (func(c, peekc, negcmp)) {
            case OKAY:
                if (stdin_lookahead != peekc && fp.is_stdin) peekc = fp.getc();
                break;
            case EATONE:
                peekc = fp.getc();
                break;
            case EVALREG:
                c = peekc;
                peekc = fp.getc();
                stdin_lookahead = peekc;
                if (!register_get(c, datum)) break;
                push(std::move(datum));
                [[fallthrough]];
            case EVALTOS:
                if (stdin_lookahead != peekc && fp.is_stdin) peekc = fp.getc();
                if (pop(datum)) {
                    if (datum.type == NUMBER) {
                        push(std::move(datum));
                    } else if (evalstr(datum) == QUIT) {
                        if (!unwind_noexit) return FAIL;
                        err("Q command argument exceeded string execution depth\n");
                    }
                }
                break;
            case QUIT:
                if (!unwind_noexit) return FAIL;
                err("Q command argument exceeded string execution depth\n");
                if (stdin_lookahead != peekc && fp.is_stdin) peekc = fp.getc();
                break;
            case INT: {
                input_pushback = c;
                fp.ungetc(peekc);
                auto input = [&]() -> int {
                    if (input_pushback != EOF) {
                        int ch = input_pushback;
                        input_pushback = EOF;
                        return ch;
                    }
                    return fp.getc();
                };
                Num n = getnum(input, &peekc);
                push(num_val(std::move(n)));
                break;
            }
            case STR:
                fp.ungetc(peekc);
                push(str_val(readstring(fp, '[', ']')));
                peekc = fp.getc();
                break;
            case SYSTEM: {
                fp.ungetc(peekc);
                std::string cmd = readstring(fp, '\n', '\n');
                size_t nul = cmd.find('\0');
                if (nul != std::string::npos) cmd.resize(nul);
                system(cmd);
                peekc = fp.getc();
                break;
            }
            case COMMENT:
                while (peekc != EOF && peekc != '\n') peekc = fp.getc();
                if (peekc != EOF) peekc = fp.getc();
                break;
            case NEGCMP:
                next_negcmp = 1;
                break;
            case EOF_ERROR:
                err("unexpected EOF\n");
                return FAIL;
            default:
                break;
        }
    }
    return OKAY;
}

// -e: dc_evalstr(). False when dc is to stop (q).
int Dc::eval_cmdline(const std::string& s) {
    Val v = str_val(s);
    switch (evalstr(v)) {
        case OKAY: return OKAY;
        case QUIT: return unwind_noexit ? OKAY : FAIL;
        default: return FAIL;
    }
}

void Dc::try_file(const std::string& name) {
    if (name == "-" || name == "/dev/stdin") {
        if (evalfile(in) != OKAY) throw Exit{1};
        return;
    }
    std::string p = c_.path(name);
    std::string text;
    if (name != "/dev/null") {
        vfs::Stat st = vfs::stat(p);
        if (!st.exists) {
            err("Could not open file " + name + "\n");
            return;
        }
        if (st.is_dir) {
            err("Will not attempt to process directory " + name + "\n");
            return;
        }
        std::string e;
        if (!vfs::read_file(p, text, SIZE_MAX, &e)) {
            err("Could not open file " + name + "\n");
            return;
        }
    }
    Stream fp;
    fp.data = &text;
    if (evalfile(fp) != OKAY) throw Exit{1};
}

// Debian's dc runs ~/.dcrc first.
void Dc::try_rcfile() {
    bool found;
    std::string home = env("HOME", found);
    if (!found) return;
    std::string p = c_.path(home + "/.dcrc"), text;
    vfs::Stat st = vfs::stat(p);
    if (!st.exists || st.is_dir || !vfs::read_file(p, text)) return;
    Stream fp;
    fp.data = &text;
    if (evalfile(fp) != OKAY) throw Exit{1};
}

void Dc::usage(bool to_err) {
    std::string u = "Usage: " + prog + " [OPTION] [file ...]\n"
                    "  -e, --expression=EXPR    evaluate expression\n"
                    "  -f, --file=FILE          evaluate contents of file\n"
                    "  -h, --help               display this help and exit\n"
                    "  -V, --version            output version information and exit\n"
                    "\n";
    if (to_err)
        err_raw(u);
    else
        out(u);
    out("Email bug reports to:  bug-dc@gnu.org .\n");   // stdout, even after an error
}

int Dc::main(const std::vector<std::string>& args) {
    const std::string argv0 = args.empty() ? "dc" : args[0];
    prog = argv0.substr(argv0.rfind('/') == std::string::npos ? 0 : argv0.rfind('/') + 1);
    in.data = c_.has_in && c_.in ? c_.in : &empty;
    in.is_stdin = true;
    try {
        bool found;
        env("POSIXLY_CORRECT", found);
        const bool posixly = found;
        try_rcfile();
        // getopt_long(argc, argv, "hVe:f:"): options run in order, the
        // files after them all (GNU moves operands to the end).
        std::vector<std::string> files;
        bool did_eval = false;
        size_t k = 1;
        auto bad = [&](const std::string& m) {
            err_raw(argv0 + ": " + m + "\n");
            usage(true);
            flush();
            return 1;
        };
        // What an option does; >= 0 means dc is done, with that status.
        auto run = [&](char opt, const std::string& arg) -> int {
            switch (opt) {
                case 'e':
                    if (eval_cmdline(arg) != OKAY) return 0;
                    did_eval = true;
                    break;
                case 'f':
                    try_file(arg);
                    did_eval = true;
                    break;
                case 'h':
                    usage(false);
                    return 0;
                case 'V':
                    out("dc (nxsh) works like GNU dc 1.4.1\n\n"
                        "Copyright 1994, 1997, 1998, 2000, 2001, 2003-2006, 2008, 2010, 2012-2017 Free Software Foundation, Inc.\n"
                        "This is free software; see the source for copying conditions.  There is NO\n"
                        "warranty; not even for MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE,\n"
                        "to the extent permitted by law.\n");
                    return 0;
            }
            return -1;
        };
        for (; k < args.size(); k++) {
            const std::string& a = args[k];
            if (a == "--") {
                k++;
                break;
            }
            if (a.size() < 2 || a[0] != '-') {
                if (posixly) break;
                files.push_back(a);
                continue;
            }
            if (a[1] == '-') {
                static const char* const longs[] = {"expression", "file", "help", "version"};
                static const char shorts[] = "efhV";
                std::string name = a.substr(2), value;
                bool has_value = false;
                size_t eq = name.find('=');
                if (eq != std::string::npos) {
                    value = name.substr(eq + 1);
                    name.resize(eq);
                    has_value = true;
                }
                int found_at = -1;
                for (int j = 0; j < 4; j++) {
                    if (name == longs[j]) {
                        found_at = j;
                        break;
                    }
                    if (strncmp(longs[j], name.c_str(), name.size()) == 0) found_at = found_at == -1 ? j : -2;
                }
                if (found_at < 0) return bad("unrecognized option '" + a + "'");
                char opt = shorts[found_at];
                if (opt == 'e' || opt == 'f') {
                    if (!has_value) {
                        if (k + 1 >= args.size())
                            return bad(std::string("option '--") + longs[found_at] + "' requires an argument");
                        value = args[++k];
                    }
                } else if (has_value) {
                    return bad(std::string("option '--") + longs[found_at] + "' doesn't allow an argument");
                }
                int r = run(opt, value);
                if (r >= 0) {
                    flush();
                    return r;
                }
                continue;
            }
            for (size_t j = 1; j < a.size(); j++) {
                char opt = a[j];
                if (!strchr("hVef", opt)) return bad(std::string("invalid option -- '") + opt + "'");
                std::string value;
                if (opt == 'e' || opt == 'f') {
                    if (j + 1 < a.size()) {
                        value = a.substr(j + 1);
                    } else {
                        if (k + 1 >= args.size()) return bad(std::string("option requires an argument -- '") + opt + "'");
                        value = args[++k];
                    }
                    j = a.size();
                }
                int r = run(opt, value);
                if (r >= 0) {
                    flush();
                    return r;
                }
            }
        }
        for (; k < args.size(); k++) files.push_back(args[k]);
        for (auto& f : files) {
            try_file(f);
            did_eval = true;
        }
        if (!did_eval && evalfile(in) != OKAY) {
            flush();
            return 1;
        }
        flush();
        return 0;
    } catch (const Exit& e) {
        flush();
        return e.code;
    } catch (...) {
        flush();
        throw;
    }
}

}  // namespace

int c_bc(Cmd& c) {
    Bc bc(c);
    return bc.main(c.args);
}

int c_dc(Cmd& c) {
    Dc dc(c);
    return dc.main(c.args);
}

}  // namespace oc::nxsh
