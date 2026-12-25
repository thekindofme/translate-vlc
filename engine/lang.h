#pragma once
#include <string>
std::string lang_code(const std::string &tag);   // "hin", "hi-IN", "Hindi" -> "hi"; "" when unknown
std::string lang_name(const std::string &code);  // "hi" -> "Hindi"
bool lang_indic(const std::string &code);        // served by the Indian-language model
bool lang_core(const std::string &code);         // served by the 14-language model
bool lang_no_spaces(const std::string &code);
// Hindi number words as digits, for the translator only.
std::string digits_for_translation(const std::string &text, const std::string &lang);
