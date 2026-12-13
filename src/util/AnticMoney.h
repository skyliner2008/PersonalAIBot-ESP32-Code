/**
 * @file AnticMoney.h
 * @brief T225: the anticipation's results in US dollars - the user's account (balance, spread in points, lot size,
 *        leverage) on top of the R the views are measured in.
 *
 * Pure (no Arduino), shared by MarketAnticipation.cpp and host_tests. A trade is entered at the chart's price plus the
 * spread (a BUY at the ask, a SELL closed at the ask), so every finished trade pays the spread once:
 *   P/L = (R x the distance to the SL) x dollars-per-price-unit - the spread in dollars
 *   dollars-per-price-unit = contract x lot (quote USD) or contract x lot / price (USD the base: USDJPY, USDTHB ...)
 * Only what has a known contract and a dollar quote is counted (no guessed rate for EURGBP or a Thai stock).
 */
#pragma once

#include <math.h>
#include <stdio.h>

#include <algorithm>
#include <string>

namespace anticmoney {

/** The user's account (the defaults asked for 2026-11-19: 1000 USD, 32 points, 0.01 lot, 1:2000). */
struct Account {
    double balance = 1000;      // USD
    double spreadPoints = 32;   // points of the symbol (gold: 1 point = 0.01 -> 32 points = 0.32)
    double lot = 0.01;
    double leverage = 2000;     // 1:leverage
};

inline Account clampAccount(Account a) {
    auto fix = [](double v, double lo, double hi, double dflt) { return isfinite(v) ? std::min(hi, std::max(lo, v)) : dflt; };
    a.balance = fix(a.balance, 1, 1e9, 1000);
    a.spreadPoints = fix(a.spreadPoints, 0, 100000, 32);
    a.lot = round(fix(a.lot, 0.01, 100, 0.01) * 100) / 100;
    a.leverage = fix(a.leverage, 1, 10000, 2000);
    return a;
}

enum class Quote : unsigned char { None, Usd, UsdBase };

/** How one lot of a symbol turns into dollars. ok = false: not counted (unknown contract or not quoted in USD). */
struct Spec {
    bool ok = false;
    double contract = 0;   // units a lot: gold 100 oz, silver 5000 oz, FX 100,000, coins 1
    double point = 0;      // the price step "a point" means
    Quote quote = Quote::None;
};

inline Spec specOf(const char* symbol) {
    std::string s;
    for (const char* p = symbol ? symbol : ""; *p; p++) {
        if (*p == ':') s.clear();  // "OANDA:XAUUSD" -> "XAUUSD"
        else s += (char)toupper((unsigned char)*p);
    }
    auto has = [&](const char* x) { return s.find(x) != std::string::npos; };
    auto endsUsd = [&] {
        return (s.size() > 3 && s.compare(s.size() - 3, 3, "USD") == 0) || (s.size() > 4 && s.compare(s.size() - 4, 4, "USDT") == 0) ||
               (s.size() > 4 && s.compare(s.size() - 4, 4, "USDC") == 0);
    };
    Spec x;
    if (has("XAU") || s == "GOLD") return {true, 100, 0.01, Quote::Usd};
    if (has("XAG") || s == "SILVER") return {true, 5000, 0.001, Quote::Usd};
    if ((has("BTC") || has("ETH")) && endsUsd()) return {true, 1, 0.01, Quote::Usd};
    static const char* const kFx[] = {"USD", "EUR", "GBP", "JPY", "AUD", "NZD", "CAD", "CHF", "THB", "SGD", "HKD", "CNH", nullptr};
    auto isCcy = [](const std::string& c) {
        for (const char* const* k = kFx; *k; k++) {
            if (c == *k) return true;
        }
        return false;
    };
    if (s.size() == 6 && isCcy(s.substr(0, 3)) && isCcy(s.substr(3))) {
        const std::string base = s.substr(0, 3), quote = s.substr(3);
        x.contract = 100000;
        x.point = quote == "JPY" || quote == "THB" ? 0.001 : 0.00001;
        if (quote == "USD") x.quote = Quote::Usd;
        else if (base == "USD") x.quote = Quote::UsdBase;
        x.ok = x.quote != Quote::None;
    }
    return x;
}

/** Dollars a price unit moves, for the account's lot; 0 = not counted. */
inline double usdPerUnit(const Spec& sp, const Account& a, double price) {
    if (!sp.ok) return 0;
    const double units = sp.contract * a.lot;
    if (sp.quote == Quote::Usd) return units;
    return price > 0 ? units / price : 0;
}

inline double spreadUsd(const Spec& sp, const Account& a, double price) { return a.spreadPoints * sp.point * usdPerUnit(sp, a, price); }

/** The margin the position holds: the notional in USD / leverage. */
inline double marginUsd(const Spec& sp, const Account& a, double price) {
    if (!sp.ok || !(a.leverage > 0)) return 0;
    const double notional = sp.quote == Quote::UsdBase ? sp.contract * a.lot : sp.contract * a.lot * price;
    return notional / a.leverage;
}

/** A finished trade's P/L in USD: `r` (TP +RR, SL -1, Expired the move) x `risk` (|entry - SL|), less the spread. */
inline double pnlUsd(const Spec& sp, const Account& a, double entry, double risk, double r) {
    const double per = usdPerUnit(sp, a, entry);
    return per > 0 ? r * risk * per - spreadUsd(sp, a, entry) : 0;
}

/** A planned trade in USD: what the SL costs and the TP pays (the spread in both), the margin. */
struct Plan {
    bool ok = false;
    double risk = 0, reward = 0, spread = 0, margin = 0;
    double riskPct = 0;        // of the balance
    double marginLevel = 0;    // equity / margin x 100 at the entry
};

inline Plan plan(const Spec& sp, const Account& a, double entry, double sl, double tp) {
    Plan p;
    const double per = usdPerUnit(sp, a, entry);
    if (!(per > 0) || !(entry > 0)) return p;
    p.ok = true;
    p.spread = spreadUsd(sp, a, entry);
    if (sl > 0) p.risk = fabs(entry - sl) * per + p.spread;
    if (tp > 0) p.reward = fabs(tp - entry) * per - p.spread;
    p.margin = marginUsd(sp, a, entry);
    p.riskPct = a.balance > 0 ? p.risk / a.balance * 100 : 0;
    p.marginLevel = p.margin > 0 ? a.balance / p.margin * 100 : 0;
    return p;
}

/** "+$12.34" / "-$3.52" */
inline std::string usd(double v) {
    char b[32];
    snprintf(b, sizeof(b), "%s$%.2f", v < 0 ? "-" : "+", fabs(v));
    return b;
}

/** "บัญชี $1000 · lot 0.01 · spread 32 จุด · 1:2000" */
inline std::string accountLine(const Account& a) {
    char b[120];
    snprintf(b, sizeof(b), "บัญชี $%.2f · lot %.2f · spread %g จุด · leverage 1:%g", a.balance, a.lot, a.spreadPoints, a.leverage);
    return b;
}

}  // namespace anticmoney
