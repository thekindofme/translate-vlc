#include "lang.h"
#include <algorithm>
#include <cstring>
static const struct { const char *code, *iso3, *alt, *name; } L[] = {
    {"en","eng","","English"},{"hi","hin","","Hindi"},{"ta","tam","","Tamil"},{"te","tel","","Telugu"},
    {"bn","ben","","Bengali"},{"mr","mar","","Marathi"},{"ml","mal","","Malayalam"},{"kn","kan","","Kannada"},
    {"gu","guj","","Gujarati"},{"pa","pan","","Punjabi"},{"ur","urd","","Urdu"},{"or","ori","","Odia"},
    {"as","asm","","Assamese"},{"ne","nep","","Nepali"},{"sa","san","","Sanskrit"},{"sd","snd","","Sindhi"},
    {"si","sin","","Sinhala"},{"ja","jpn","","Japanese"},{"zh","zho","chi","Chinese"},{"yue","yue","","Cantonese"},
    {"ko","kor","","Korean"},{"ar","ara","","Arabic"},{"de","deu","ger","German"},{"el","ell","gre","Greek"},
    {"es","spa","","Spanish"},{"fr","fra","fre","French"},{"it","ita","","Italian"},{"nl","nld","dut","Dutch"},
    {"pl","pol","","Polish"},{"pt","por","","Portuguese"},{"vi","vie","","Vietnamese"},{"ru","rus","","Russian"},
    {"uk","ukr","","Ukrainian"},{"tr","tur","","Turkish"},{"fa","fas","per","Persian"},{"th","tha","","Thai"},
    {"id","ind","","Indonesian"},{"ms","msa","may","Malay"},{"tl","tgl","fil","Filipino"},{"sv","swe","","Swedish"},
    {"no","nor","nob","Norwegian"},{"da","dan","","Danish"},{"fi","fin","","Finnish"},{"is","isl","ice","Icelandic"},
    {"cs","ces","cze","Czech"},{"sk","slk","slo","Slovak"},{"hu","hun","","Hungarian"},{"ro","ron","rum","Romanian"},
    {"bg","bul","","Bulgarian"},{"sr","srp","","Serbian"},{"hr","hrv","","Croatian"},{"bs","bos","","Bosnian"},
    {"sl","slv","","Slovenian"},{"mk","mkd","mac","Macedonian"},{"sq","sqi","alb","Albanian"},{"lt","lit","","Lithuanian"},
    {"lv","lav","","Latvian"},{"et","est","","Estonian"},{"he","heb","","Hebrew"},{"ka","kat","geo","Georgian"},
    {"hy","hye","arm","Armenian"},{"az","aze","","Azerbaijani"},{"kk","kaz","","Kazakh"},{"uz","uzb","","Uzbek"},
    {"mn","mon","","Mongolian"},{"my","mya","bur","Burmese"},{"km","khm","","Khmer"},{"lo","lao","","Lao"},
    {"bo","bod","tib","Tibetan"},{"sw","swa","","Swahili"},{"am","amh","","Amharic"},{"yo","yor","","Yoruba"},
    {"af","afr","","Afrikaans"},{"ca","cat","","Catalan"},{"gl","glg","","Galician"},{"eu","eus","baq","Basque"},
    {"cy","cym","wel","Welsh"},{"ps","pus","","Pashto"},{"so","som","","Somali"},{"la","lat","","Latin"},
};
std::string lang_code(const std::string &tag) {
    std::string t = tag.substr(0, tag.find_first_of("-_ "));
    std::transform(t.begin(), t.end(), t.begin(), ::tolower);
    if (t == "iw") t = "he";
    for (auto &l : L) if (t == l.code || t == l.iso3 || (*l.alt && t == l.alt)) return l.code;
    for (auto &l : L) if (!strcasecmp(t.c_str(), l.name)) return l.code;
    return "";
}
std::string lang_name(const std::string &c) {
    for (auto &l : L) if (c == l.code) return l.name;
    return c.empty() ? "Unknown" : c;
}
static bool in(const char *list, const std::string &c) {
    return !c.empty() && strstr(list, ("," + c + ",").c_str());
}
bool lang_indic(const std::string &c) { return in(",hi,ta,te,bn,mr,ml,kn,gu,pa,or,as,ne,sa,sd,", c); }
bool lang_core(const std::string &c) { return in(",en,fr,de,it,es,pt,el,nl,pl,zh,ja,ko,vi,ar,", c); }
bool lang_no_spaces(const std::string &c) { return in(",zh,ja,yue,th,lo,km,my,bo,", c); }
