#pragma once

/**
 * How a person reads an amount (pp-specs contracts/relay/PAYMENT.md § The price, node-services NS021): in the token's
 * units, the smallest-unit number with its last `decimals` digits after the point. The wire, configs, metrics and log
 * lines keep the integer in the smallest unit; only text a person reads goes through here. The names and the decimals
 * are held here once, so an official name or a token's own decimals change in this one place.
 */
#include <cstdint>
#include <string>
#include <string_view>

namespace pp::node {

/** The id of the native token's smallest unit: the currency of every priced relay offer. */
inline constexpr std::string_view kNativeTokenId = "pp_credit";

/** The working name of the native token's unit, none official yet (NS021): 1 PP token is 1,000,000 base units. */
inline constexpr std::string_view kNativeTokenUnitName = "PP token";

/** A token's decimals: 6 for every token today, by convention (NS021). A token's decimals never change. */
inline constexpr int TokenDecimals(std::string_view token) {
  (void)token;
  return 6;
}

/**
 * `base_units` in units of a token with `decimals` (0–18), exact over the whole 64-bit range: trailing zeros dropped,
 * no point when whole, no grouping. 1500000 at 6 reads "1.5", 1000000 reads "1", 1 reads "0.000001".
 */
inline std::string AmountInUnits(const uint64_t base_units, int decimals) {
  if (decimals < 0) {
    decimals = 0;
  } else if (decimals > 18) {
    decimals = 18;
  }
  std::string digits = std::to_string(base_units);
  const auto places = static_cast<size_t>(decimals);
  if (digits.size() <= places) {
    digits.insert(0, places + 1 - digits.size(), '0');
  }
  std::string out = digits.substr(0, digits.size() - places);
  std::string fraction = digits.substr(digits.size() - places);
  while (!fraction.empty() && fraction.back() == '0') {
    fraction.pop_back();
  }
  if (!fraction.empty()) {
    out += "." + fraction;
  }
  return out;
}

/**
 * An amount of `token` as a person reads it beside its unit: "1.5 PP token" for the native token. Another token has
 * no unit name here, so its id stands after the number, as an id.
 */
inline std::string AmountText(const uint64_t base_units, const std::string_view token) {
  std::string out = AmountInUnits(base_units, TokenDecimals(token));
  if (token == kNativeTokenId) {
    out += " ";
    out += kNativeTokenUnitName;
  } else if (!token.empty()) {
    out += " (";
    out += token;
    out += ")";
  }
  return out;
}

} // namespace pp::node
