#include "file_reading.h"

#include "constants.h"
#include "files.h"
#include "pdf.h"
#include "text.h"
#include "zip.h"

#include <QProcess>
#include <QStandardPaths>

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace {

const char *const LOG = "app.core.file_reading";
// How much of one file is read: plain text, the XML inside an Office file, and the text kept.
constexpr size_t TEXT_BYTES = 32 * 1024, OFFICE_BYTES = 256 * 1024, TEXT_CHARS = 12000;
constexpr size_t OFFICE_MEMBERS = 60;
// The bundled PDF reader takes a file whole; larger ones are left to the installed tool.
constexpr long long PDF_BYTES = 50LL * 1024 * 1024;
constexpr int PDF_TOOL_SECONDS_PER_PAGE = 4, WAIT_MILLISECONDS = 50;
// An archive's own index is parsed whole, so only one of bounded size is.
constexpr size_t INDEX_ENTRIES = 8192, INDEX_BYTES = 1024 * 1024, SUMMARY_NAMES = 40;
const Text REPLACEMENT = "\xEF\xBF\xBD";

void stop_if(const Cancelled &cancelled) {
    if (cancelled && cancelled())
        throw Interrupted("File reading stopped");
}

// ---- markup

// The entities of HTML 4 by name, each with its character; "!" marks those that also count
// without their semicolon.
const char *const ENTITIES =
    "AElig!198 AMP!38 Aacute!193 Acirc!194 Agrave!192 Alpha=913 Aring!197 Atilde!195 Auml!196 Beta=914 "
    "COPY!169 Ccedil!199 Chi=935 Dagger=8225 Delta=916 ETH!208 Eacute!201 Ecirc!202 Egrave!200 Epsilon=917 "
    "Eta=919 Euml!203 GT!62 Gamma=915 Iacute!205 Icirc!206 Igrave!204 Iota=921 Iuml!207 Kappa=922 LT!60 "
    "Lambda=923 Mu=924 Ntilde!209 Nu=925 OElig=338 Oacute!211 Ocirc!212 Ograve!210 Omega=937 Omicron=927 "
    "Oslash!216 Otilde!213 Ouml!214 Phi=934 Pi=928 Prime=8243 Psi=936 QUOT!34 REG!174 Rho=929 Scaron=352 "
    "Sigma=931 THORN!222 Tau=932 Theta=920 Uacute!218 Ucirc!219 Ugrave!217 Upsilon=933 Uuml!220 Xi=926 "
    "Yacute!221 Yuml=376 Zeta=918 aacute!225 acirc!226 acute!180 aelig!230 agrave!224 alefsym=8501 alpha=945 "
    "amp!38 and=8743 ang=8736 apos=39 aring!229 asymp=8776 atilde!227 auml!228 bdquo=8222 beta=946 "
    "brvbar!166 bull=8226 cap=8745 ccedil!231 cedil!184 cent!162 chi=967 circ=710 clubs=9827 cong=8773 "
    "copy!169 crarr=8629 cup=8746 curren!164 dArr=8659 dagger=8224 darr=8595 deg!176 delta=948 diams=9830 "
    "divide!247 eacute!233 ecirc!234 egrave!232 empty=8709 emsp=8195 ensp=8194 epsilon=949 equiv=8801 "
    "eta=951 eth!240 euml!235 euro=8364 exist=8707 fnof=402 forall=8704 frac12!189 frac14!188 frac34!190 "
    "frasl=8260 gamma=947 ge=8805 gt!62 hArr=8660 harr=8596 hearts=9829 hellip=8230 iacute!237 icirc!238 "
    "iexcl!161 igrave!236 image=8465 infin=8734 int=8747 iota=953 iquest!191 isin=8712 iuml!239 kappa=954 "
    "lArr=8656 lambda=955 lang=10216 laquo!171 larr=8592 lceil=8968 ldquo=8220 le=8804 lfloor=8970 "
    "lowast=8727 loz=9674 lrm=8206 lsaquo=8249 lsquo=8216 lt!60 macr!175 mdash=8212 micro!181 middot!183 "
    "minus=8722 mu=956 nabla=8711 nbsp!160 ndash=8211 ne=8800 ni=8715 not!172 notin=8713 nsub=8836 "
    "ntilde!241 nu=957 oacute!243 ocirc!244 oelig=339 ograve!242 oline=8254 omega=969 omicron=959 oplus=8853 "
    "or=8744 ordf!170 ordm!186 oslash!248 otilde!245 otimes=8855 ouml!246 para!182 part=8706 permil=8240 "
    "perp=8869 phi=966 pi=960 piv=982 plusmn!177 pound!163 prime=8242 prod=8719 prop=8733 psi=968 quot!34 "
    "rArr=8658 radic=8730 rang=10217 raquo!187 rarr=8594 rceil=8969 rdquo=8221 real=8476 reg!174 rfloor=8971 "
    "rho=961 rlm=8207 rsaquo=8250 rsquo=8217 sbquo=8218 scaron=353 sdot=8901 sect!167 shy!173 sigma=963 "
    "sigmaf=962 sim=8764 spades=9824 sub=8834 sube=8838 sum=8721 sup=8835 sup1!185 sup2!178 sup3!179 "
    "supe=8839 szlig!223 tau=964 there4=8756 theta=952 thetasym=977 thinsp=8201 thorn!254 tilde=732 "
    "times!215 trade=8482 uArr=8657 uacute!250 uarr=8593 ucirc!251 ugrave!249 uml!168 upsih=978 upsilon=965 "
    "uuml!252 weierp=8472 xi=958 yacute!253 yen!165 yuml!255 zeta=950 zwj=8205 zwnj=8204 ";
// What a character reference to 0x80-0x9F means: browsers read them as Windows-1252.
constexpr char32_t WINDOWS_1252[] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039,
    0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};

struct Entity {
    char32_t character;
    bool bare;  // also without a semicolon
};
constexpr size_t LONGEST_ENTITY = 8;  // "thetasym"

const std::unordered_map<Text, Entity> &entities() {
    static const std::unordered_map<Text, Entity> known = [] {
        std::unordered_map<Text, Entity> table;
        const Text all = ENTITIES;
        for (size_t begin = 0; begin < all.size();) {
            const size_t mark = all.find_first_of("!=", begin), end = all.find(' ', mark);
            table[all.substr(begin, mark - begin)] = {static_cast<char32_t>(std::stoul(all.substr(mark + 1, end - mark - 1))),
                                                      all[mark] == '!'};
            begin = end + 1;
        }
        return table;
    }();
    return known;
}

// The character a numbered reference stands for, as browsers read it; nothing for one that is not allowed.
Text referenced(unsigned long number) {
    if (number == 0 || (number >= 0xD800 && number <= 0xDFFF) || number > 0x10FFFF)
        return REPLACEMENT;
    if (number >= 0x80 && number <= 0x9F)
        return utf8(Characters(1, WINDOWS_1252[number - 0x80]));
    const bool control = (number < 0x20 && number != '\t' && number != '\n' && number != '\f' && number != '\r') || number == 0x7F;
    const bool noncharacter = (number >= 0xFDD0 && number <= 0xFDEF) || (number & 0xFFFE) == 0xFFFE;
    return control || noncharacter ? "" : utf8(Characters(1, static_cast<char32_t>(number)));
}

// html.unescape(text): "&amp;", "&#233;" and "&#xE9;" as the characters they stand for.
Text unescape(const Text &text) {
    if (text.find('&') == NONE)
        return text;
    Text result;
    for (size_t at = 0; at < text.size();) {
        if (text[at] != '&') {
            result += text[at++];
            continue;
        }
        const size_t begin = at + 1;
        if (begin < text.size() && text[begin] == '#') {
            const bool hex = begin + 1 < text.size() && (text[begin + 1] == 'x' || text[begin + 1] == 'X');
            const size_t digits = begin + (hex ? 2 : 1);
            const size_t end = std::min(text.find_first_not_of(hex ? "0123456789abcdefABCDEF" : "0123456789", digits), text.size());
            if (end > digits) {
                // A number too long to hold is past the last character anyway.
                const size_t significant = std::min(text.find_first_not_of('0', digits), end);
                const Text number = "0" + text.substr(significant, end - significant);
                result += referenced(number.size() > 9 ? 0x110000 : std::stoul(number, nullptr, hex ? 16 : 10));
                at = end + (end < text.size() && text[end] == ';');
                continue;
            }
        }
        const size_t end = std::min(text.find_first_of("\t\n\f <&#;", begin), text.size());
        const Text name = text.substr(begin, end - begin);
        const bool closed = end < text.size() && text[end] == ';';
        const auto &known = entities();
        auto found = known.find(name);
        size_t taken = name.size();
        const bool whole = found != known.end() && (closed || found->second.bare);
        if (!whole) {
            // The longest known name the text starts with: "&notit" is "¬it".
            found = known.end();
            for (taken = std::min(name.size() - (closed || name.empty() ? 0 : 1), LONGEST_ENTITY); taken >= 2; --taken) {
                const auto start = known.find(name.substr(0, taken));
                if (start != known.end() && start->second.bare) {
                    found = start;
                    break;
                }
            }
        }
        if (found == known.end()) {
            result += text[at++];
            continue;
        }
        result += utf8(Characters(1, found->second.character));
        at = begin + taken + (whole && closed);
    }
    return result;
}

// re.sub(r"<[^>]+>", " ", text): every tag as a space.
Text without_tags(const Text &text) {
    Text result;
    size_t last_close = text.rfind('>');
    if (last_close == NONE)
        return text;
    for (size_t at = 0; at < text.size();) {
        const size_t close = text[at] == '<' && at < last_close ? text.find('>', at + 1) : NONE;
        if (close == NONE || close == at + 1) {
            result += text[at++];
            continue;
        }
        result += ' ';
        at = close + 1;
    }
    return result;
}

// Whether an end tag of a paragraph or table row starts at text[at]: "</w:p>", "</row>", "</tr>".
size_t row_end(const Text &text, size_t at) {
    if (text.compare(at, 2, "</") != 0)
        return 0;
    // A prefix names the kind of document: "w:" in Word's.
    size_t name = at + 2;
    const size_t colon = text.find_first_of(":>", name);
    if (colon != NONE && colon > name && text[colon] == ':') {
        const Characters prefix = characters(text.substr(name, colon - name));
        if (std::all_of(prefix.begin(), prefix.end(), is_word))
            name = colon + 1;
    }
    for (const char *tag : {"p>", "row>", "tr>"})
        if (text.compare(name, std::char_traits<char>::length(tag), tag) == 0)
            return name + std::char_traits<char>::length(tag) - at;
    return 0;
}

// The words of an Office file's XML. The ends of paragraphs and rows become lines, which keeps
// adjacent cells and paragraphs from merging into invented words.
Text xml_text(const Text &xml) {
    Text lined;
    for (size_t at = 0; at < xml.size();) {
        const size_t size = xml[at] == '<' ? row_end(xml, at) : 0;
        if (size)
            lined += '\n';
        else
            lined += xml[at];
        at += size ? size : 1;
    }
    return unescape(without_tags(lined));
}

// ---- HTML pages, read as Python's html.parser reads a page that is fed to it once

bool is_letter(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

// Where the tag whose name starts at text[at] ends, past its attributes and their quoted values;
// NONE when the text ends first. self_closing for "<br/>".
size_t tag_end(const Text &text, size_t at, bool &self_closing) {
    const size_t size = text.size();
    const auto past = [&](size_t from, const char *set) { return std::min(text.find_first_not_of(set, from), size); };
    const auto until = [&](size_t from, const char *set) { return std::min(text.find_first_of(set, from), size); };
    size_t gap = until(at, "\t\n\r\f />");  // where the name or the last attribute ends
    at = past(gap, "\t\n\r\f /");
    // An attribute starts after a space, a slash or a quote.
    while (at < size && text[at] != '>' && std::string_view("'\"\t\n\r\f /").find(text[at - 1]) != NONE) {
        at = until(at + 1, "\t\n\r\f /=>");
        const size_t equals = past(at, "\t\n\r\f ");
        if (equals < size && text[equals] == '=') {
            const size_t value = past(equals + 1, "\t\n\r\f ");
            const bool quoted = value < size && (text[value] == '"' || text[value] == '\'');
            const size_t closing = quoted ? text.find(text[value], value + 1) : NONE;
            if (!quoted)
                at = until(value, ">\t\n\r\f ");
            else if (closing != NONE)
                at = closing + 1;
            else if (value > equals + 1)
                at = value;  // a quote that never closes starts the next attribute's name
        }
        gap = at;
        at = past(gap, "\t\n\r\f /");
    }
    if (at == size || text[at] != '>')
        return NONE;
    self_closing = at > gap && text[at - 1] == '/';
    return at + 1;
}

// Where the comment whose text starts at text[at] ends: after "-->" or "--!>".
size_t comment_end(const Text &text, size_t at) {
    for (size_t dashes = text.find("--", at); dashes != NONE; dashes = text.find("--", dashes + 1)) {
        const size_t close = dashes + 2 + (text.compare(dashes + 2, 1, "!") == 0);
        if (close < text.size() && text[close] == '>')
            return close + 1;
    }
    // "<!-->" and "<!--->" are whole comments.
    const size_t close = at + (text.compare(at, 1, "-") == 0);
    return close < text.size() && text[close] == '>' ? close + 1 : NONE;
}

// Where the end tag of an element starts at or after text[at]: "</title" before a space, "/" or ">".
size_t end_tag(const Text &text, const Text &element, size_t at) {
    for (size_t open = text.find("</", at); open != NONE; open = text.find("</", open + 1)) {
        const size_t after = open + 2 + element.size();
        if (after < text.size() && lowered(text.substr(open + 2, element.size())) == element
            && std::string_view("\t\n\r\f />").find(text[after]) != NONE)
            return open;
    }
    return NONE;
}

// What an HTML page says: the text between its tags without scripts and styles, a new line where
// a block ends. Markup that the end of the text cuts off is left out, with all that follows it.
Text html_text(const Text &html) {
    static const std::unordered_set<Text> blocks = {"p", "div", "tr", "li", "h1", "h2", "h3", "section", "article"};
    // Elements whose contents are text up to their own end tag.
    static const std::unordered_set<Text> verbatim = {"script", "style", "xmp", "iframe", "noembed", "noframes",
                                                      "plaintext", "textarea", "title"};
    const size_t size = html.size();
    std::vector<Text> parts;
    Text element;  // the one of those being read
    for (size_t at = 0; at < size;) {
        size_t open = element.empty() ? html.find('<', at) : element == "plaintext" ? size : end_tag(html, element, at);
        if (open == NONE) {
            // A reference may be cut off where the text ends.
            const size_t reference = html.rfind('&');
            const bool cut = reference != NONE && reference >= at && reference + 34 >= size
                             && html.find_first_of("\t\n\r\f ;", reference) == NONE;
            if (cut || !element.empty())
                break;
            open = size;
        }
        if (open > at && element != "script" && element != "style") {
            // References count in ordinary text, titles and text areas.
            const bool references = element.empty() || element == "title" || element == "textarea";
            parts.push_back(references ? unescape(html.substr(at, open - at)) : html.substr(at, open - at));
        }
        at = open;
        if (at == size)
            break;
        const char next = at + 1 < size ? html[at + 1] : '\0';
        const bool closing = next == '/';
        const size_t name = at + 1 + closing;
        size_t end;
        if (name < size && is_letter(html[name])) {
            bool self_closing = false;
            end = tag_end(html, name, self_closing);
            if (end == NONE)
                break;
            const Text tag = lowered(html.substr(name, html.find_first_of("\t\n\r\f />", name) - name));
            // "<p/>" is a whole block.
            if ((closing || self_closing) && blocks.count(tag))
                parts.push_back("\n");
            element = !closing && !self_closing && verbatim.count(tag) ? tag : "";
        } else if (html.compare(at, 4, "<!--") == 0) {
            end = comment_end(html, at + 4);
        } else if (closing || next == '!' || next == '?') {
            // Declarations, instructions and end tags without a name say nothing.
            const bool section = html.compare(at, 9, "<![CDATA[") == 0;
            const size_t close = section ? html.find("]]>", at + 9) : html.find('>', at + 2);
            end = close == NONE ? NONE : close + (section ? 3 : 1);
        } else if (next) {
            parts.push_back("<");
            end = at + 1;
        } else {
            break;
        }
        if (end == NONE)
            break;
        at = end;
    }
    Text text;
    for (size_t index = 0; index < parts.size(); ++index)
        text += (index ? " " : "") + parts[index];
    return text;
}

// ---- PDFs

// Where the PDF text tool is installed; empty when it is not.
QString pdf_tool() {
    return QStandardPaths::findExecutable(QStringLiteral("pdftotext"));
}

// What the installed PDF text tool reads from the first pages; "" when it is not installed, fails
// or finds nothing.
Text pdf_tool_text(const Text &path, int pages, const Cancelled &cancelled) {
    const QString tool = pdf_tool();
    if (tool.isEmpty())
        return "";
    // Stopped outright when reading ends before the tool does.
    struct Tool : QProcess {
        ~Tool() override {
            if (state() != NotRunning) {
                kill();
                waitForFinished(-1);
            }
        }
    } process;
    process.start(tool, {QStringLiteral("-f"), QStringLiteral("1"), QStringLiteral("-l"), QString::number(pages),
                         QStringLiteral("-nopgbrk"), QString::fromStdString(path), QStringLiteral("-")});
    const double deadline = monotonic() + PDF_TOOL_SECONDS_PER_PAGE * pages;
    do {
        stop_if(cancelled);
        if (monotonic() >= deadline)
            throw Failure::io("The PDF text tool took longer than " + std::to_string(PDF_TOOL_SECONDS_PER_PAGE * pages) + " seconds");
    } while (!process.waitForFinished(WAIT_MILLISECONDS) && process.state() != QProcess::NotRunning);
    if (process.error() == QProcess::FailedToStart)
        throw Failure::io("Could not start the PDF text tool: " + process.errorString().toStdString());
    if (process.exitStatus() == QProcess::CrashExit || process.exitCode()) {
        log(Level::Warning, LOG, "PDF reader failed for " + path + " (exit " + std::to_string(process.exitCode()) + "): "
                                     + strip(decoded(process.readAllStandardError().left(2048).toStdString())));
        return "";
    }
    const Text text = decoded(process.readAllStandardOutput().left(static_cast<qsizetype>(PDF_PAGE_CHARS) * pages).toStdString());
    return strip(text).empty() ? "" : text;
}

Text pdf_words(const Text &path, int pages, const Cancelled &cancelled) {
    stop_if(cancelled);
    const Text text = pdf_tool_text(path, pages, cancelled);
    if (!text.empty())
        return text;
    // The bundled reader also opens what the tool cannot: encrypted PDFs, or any PDF without the tool.
    if (info_of(path).size <= PDF_BYTES) {
        try {
            return pdf_text(path, pages, cancelled);
        } catch (const Failure &error) {
            log(Level::Warning, LOG, "PDF reader failed for " + path + ": " + error.text());
        }
    }
    return "";
}

// ---- Office files and archives

// The digits of a name such as "ppt/slides/slide12.xml" between its two fixed parts; "" for any other name.
Text number_in(const Text &name, std::string_view before, std::string_view after) {
    if (!starts_with(name, before) || !ends_with(name, after) || name.size() <= before.size() + after.size())
        return "";
    const Text digits = name.substr(before.size(), name.size() - before.size() - after.size());
    return digits.find_first_not_of("0123456789") == NONE ? digits : "";
}

// The archive's members named with a number between two fixed parts, without repeats.
std::vector<Text> numbered(const ZipArchive &archive, std::string_view before, std::string_view after) {
    std::vector<Text> names;
    for (const ZipMember &member : archive.members)
        if (!number_in(member.name, before, after).empty() && std::find(names.begin(), names.end(), member.name) == names.end())
            names.push_back(member.name);
    return names;
}

// A presentation's slides in the order they are shown.
std::vector<Text> slides(const ZipArchive &archive) {
    std::vector<Text> names = numbered(archive, "ppt/slides/slide", ".xml");
    const auto number = [](const Text &name) {
        const Text digits = number_in(name, "ppt/slides/slide", ".xml");
        return digits.substr(std::min(digits.find_first_not_of('0'), digits.size() - 1));
    };
    std::stable_sort(names.begin(), names.end(), [&](const Text &one, const Text &other) {
        const Text first = number(one), second = number(other);
        return first.size() != second.size() ? first.size() < second.size() : first < second;
    });
    if (names.size() > OFFICE_MEMBERS)
        names.resize(OFFICE_MEMBERS);
    return names;
}

// The members that hold what an Office file says.
std::vector<Text> office_members(const ZipArchive &archive, const Text &extension) {
    if (extension == ".pptx")
        return slides(archive);
    if (extension != ".xlsx")
        return {extension == ".docx" ? "word/document.xml" : "content.xml"};
    // The strings the cells share, then the sheets with their own.
    std::vector<Text> members = numbered(archive, "xl/worksheets/sheet", ".xml");
    std::sort(members.begin(), members.end());
    const bool shared = std::any_of(archive.members.begin(), archive.members.end(),
                                    [](const ZipMember &member) { return member.name == "xl/sharedStrings.xml"; });
    if (shared)
        members.insert(members.begin(), "xl/sharedStrings.xml");
    if (members.size() > OFFICE_MEMBERS)
        members.resize(OFFICE_MEMBERS);
    return members;
}

Text office_text(const Text &path, const Text &extension, const Cancelled &cancelled) {
    ZipArchive archive(path);
    Text text;
    size_t remaining = OFFICE_BYTES;
    bool following = false;
    for (const Text &name : office_members(archive, extension)) {
        stop_if(cancelled);
        const ZipMember &member = archive.member(name);
        const size_t size = static_cast<size_t>(std::min<unsigned long long>(member.size, remaining));
        text += (following ? " " : "") + xml_text(decoded(archive.read(member, size)));
        following = true;
        remaining -= size;
        if (!remaining)
            break;
    }
    return text;
}

// collections.Counter: how often each name was seen.
struct Counts {
    std::vector<std::pair<Text, size_t>> seen;  // in the order first seen
    std::unordered_map<Text, size_t> places;

    void add(const Text &name) {
        const auto [place, fresh] = places.emplace(name, seen.size());
        if (fresh)
            seen.emplace_back(name, 0);
        ++seen[place->second].second;
    }
    // The most frequent first; equal counts stay in the order first seen.
    std::vector<std::pair<Text, size_t>> most_common() const {
        std::vector<std::pair<Text, size_t>> sorted = seen;
        std::stable_sort(sorted.begin(), sorted.end(), [](const auto &one, const auto &other) { return one.second > other.second; });
        return sorted;
    }
};

// Member names from the ZIP index alone; nothing when the index is too large to parse. A listing
// longer than the limit skips folders that merely wrap everything, collapses the remaining
// folders to file counts and adds a count of file types, so a large archive is described by its
// layout, not its first names.
std::optional<Text> archive_summary(const Text &path, const Cancelled &cancelled) {
    stop_if(cancelled);
    {
        // The index is bounded before it is parsed: its end record, that record's longest comment
        // and a ZIP64 locator fit in the file's last bytes.
        constexpr size_t TAIL = 65577;
        Reader file(path);
        const long long size = file.size();
        file.seek(std::max(0LL, size - static_cast<long long>(TAIL)));
        const Text tail = file.read(TAIL);
        const size_t end = tail.rfind("PK\x05\x06");
        if (end == NONE || end + 22 > tail.size())
            throw Failure::value("Archive directory is missing or truncated");
        const auto number = [&](size_t at, size_t bytes) {
            size_t value = 0;
            for (size_t index = bytes; index-- > 0;)
                value = value << 8 | static_cast<unsigned char>(tail[at + index]);
            return value;
        };
        // ZIP64 records can override the ordinary record's declared limits.
        const bool zip64 = end >= 20 && tail.compare(end - 20, 4, "PK\x06\x07") == 0;
        if (zip64 || number(end + 10, 2) > INDEX_ENTRIES || number(end + 12, 4) > INDEX_BYTES)
            return std::nullopt;
    }
    stop_if(cancelled);
    const ZipArchive archive(path);
    stop_if(cancelled);
    std::vector<Text> names;
    for (const ZipMember &member : archive.members)
        if (!member.is_folder())
            names.push_back(member.name);
    const auto joined_by = [](const std::vector<Text> &items, const char *separator, size_t limit = NONE) {
        Text text;
        for (size_t index = 0; index < std::min(items.size(), limit); ++index)
            text += (index ? separator : "") + items[index];
        return text;
    };
    Text text = "Archive member names (" + std::to_string(names.size()) + " file" + (names.size() == 1 ? "" : "s") + ")";
    if (names.size() <= SUMMARY_NAMES)
        return text + ": " + joined_by(names, ", ");
    std::vector<std::vector<Text>> paths;
    for (const Text &name : names) {
        paths.emplace_back();
        size_t begin = 0;
        for (size_t slash; (slash = name.find('/', begin)) != NONE; begin = slash + 1)
            paths.back().push_back(name.substr(begin, slash - begin));
        paths.back().push_back(name.substr(begin));
    }
    // The folders every file is inside of say nothing about the files.
    size_t depth = 0;
    const auto wraps_all = [&] {
        return std::all_of(paths.begin(), paths.end(),
                           [&](const std::vector<Text> &parts) { return parts.size() > depth + 1 && parts[depth] == paths[0][depth]; });
    };
    while (wraps_all())
        ++depth;
    if (depth)
        text += ", all inside " + joined_by(paths[0], "/", depth) + "/";
    Counts folders, types;
    std::vector<Text> files;
    for (const std::vector<Text> &parts : paths) {
        if (parts.size() > depth + 1)
            folders.add(parts[depth] + "/");
        else
            files.push_back(parts[depth]);
        const Text &name = parts.back();
        types.add(name.find('.', 1) == NONE ? "no extension" : "." + lower(name.substr(name.rfind('.') + 1)));
    }
    std::vector<Text> entries;
    for (const auto &[folder, files_inside] : folders.most_common())
        entries.push_back(folder + " (" + std::to_string(files_inside) + " files)");
    entries.insert(entries.end(), files.begin(), files.end());
    text += ": " + joined_by(entries, ", ", SUMMARY_NAMES);
    if (entries.size() > SUMMARY_NAMES)
        text += ", and " + std::to_string(entries.size() - SUMMARY_NAMES) + " more";
    std::vector<Text> kinds;
    for (const auto &[kind, files_of_kind] : types.most_common())
        if (kinds.size() < 8)
            kinds.push_back(kind + " " + std::to_string(files_of_kind));
    return text + "\nFile types: " + joined_by(kinds, ", ");
}

// ---- plain text

bool garbled(const Text &text) {
    size_t replaced = 0;
    for (size_t at = 0; (at = text.find(REPLACEMENT, at)) != NONE; at += REPLACEMENT.size())
        ++replaced;
    return text.find('\0') != NONE || replaced > std::max<size_t>(2, length(text) / 100);
}

// What the first bytes of a text file say; nothing when they are no text.
std::optional<Text> plain_text(const Text &path) {
    const Text bytes = Reader(path).read(TEXT_BYTES);
    const std::string_view all = bytes;
    Text text;
    // UTF-16 says its byte order in its first two bytes.
    if (starts_with(bytes, "\xFF\xFE") || starts_with(bytes, "\xFE\xFF"))
        text = utf16_decoded(all.substr(2), bytes[0] == '\xFF');
    else
        text = decoded(all.substr(starts_with(bytes, "\xEF\xBB\xBF") ? 3 : 0));
    // Older text files use the system's own code page (an operating system setting).
    if (garbled(text))
        text = locale_decoded(bytes);
    if (garbled(text))
        return std::nullopt;
    return text;
}

void could_not_read(const Text &path, const Failure &error) {
    log(Level::Warning, LOG, "Could not read file content: " + path + ": " + error.text());
}

}  // namespace

bool pdf_tool_installed() {
    return !pdf_tool().isEmpty();
}

Text compact(const Text &text) {
    Characters plain;
    for (char32_t character : characters(nfkc(text))) {
        if (character == 0x2018 || character == 0x2019)
            character = '\'';
        else if (character == 0x201C || character == 0x201D)
            character = '"';
        else if (character == 0x2013 || character == 0x2014)
            character = '-';
        // Control characters are dropped, except those that count as whitespace.
        const bool control = character < 32 || (character >= 127 && character < 160);
        if (!control || is_space(character))
            plain += character;
    }
    return squeezed(utf8(plain));
}

Text read_content(const FileEntry &entry, long long read_limit, size_t max_chars, const Cancelled &cancelled) {
    stop_if(cancelled);
    if (read_limit <= 0)
        return "";
    const Text &path = entry.abs_path, &extension = entry.extension;
    Text text;
    try {
        if (extension == ".pdf") {
            text = pdf_words(path, 3, cancelled);
        } else if (extension == ".pptx") {
            ZipArchive archive(path);
            Text xml;
            for (const Text &slide : slides(archive))
                xml += (xml.empty() ? "" : " ") + decoded(archive.read(archive.member(slide), 100'000));
            text = unescape(without_tags(xml));
        } else if (extension == ".docx" || extension == ".xlsx") {
            ZipArchive archive(path);
            const ZipMember &member = archive.member(extension == ".docx" ? "word/document.xml" : "xl/sharedStrings.xml");
            text = unescape(without_tags(decoded(archive.read(member, 200'000))));
        } else if (extension == ".zip" && entry.size_bytes < 500'000'000) {
            const ZipArchive archive(path);
            text = "Archive entries: ";
            for (size_t index = 0; index < std::min<size_t>(archive.members.size(), 25); ++index)
                text += (index ? ", " : "") + archive.members[index].name;
        } else if (READABLE_EXTENSIONS.count(extension)) {
            const size_t bytes = static_cast<size_t>(std::min<long long>(read_limit, std::max<long long>(1200, max_chars * 3)));
            text = decoded(Reader(path).read(bytes));
        }
    } catch (const Failure &error) {
        // A protected or newer archive is the caller's to report.
        if (error.kind == Failure::Runtime)
            throw;
        could_not_read(path, error);
    }
    return first(squeezed(text), max_chars);
}

ContentEvidence extract_evidence(const FileEntry &entry, const Cancelled &cancelled) {
    static const Extensions office = extensions(".docx .pptx .xlsx .odt .ods .odp");
    // A file without an extension is tried as text; the decoding check rejects binary data.
    static const Extensions plain = merged({READABLE_EXTENSIONS, extensions(".m .tex .tsv .ipynb"), Extensions{""}});
    stop_if(cancelled);
    const Text &path = entry.abs_path, extension = lower(entry.extension);
    Text text, status = "content";
    try {
        if (extension == ".pdf") {
            text = pdf_words(path, 3, cancelled);
        } else if (office.count(extension)) {
            text = office_text(path, extension, cancelled);
        } else if (extension == ".zip") {
            // Only the archive's own index at its end is read, within fixed bounds, whatever the
            // archive's size; an index too large to parse falls back to the name.
            const std::optional<Text> summary = archive_summary(path, cancelled);
            if (!summary)
                return {"unsupported", ""};
            text = *summary;
            status = "archive_listing";
        } else if (plain.count(extension)) {
            const std::optional<Text> said = plain_text(path);
            if (!said)
                return {"unreadable", ""};
            text = extension == ".html" || extension == ".htm" ? html_text(*said) : *said;
        } else {
            return {"unsupported", ""};
        }
    } catch (const Failure &error) {
        could_not_read(path, error);
        return {"unreadable", ""};
    }
    // Lines are kept: they separate fields and paragraphs for the model.
    Text kept;
    bool following = false;
    for (const Text &line : lines_of(text)) {
        if (strip(line).empty())
            continue;
        kept += (following ? "\n" : "") + compact(line);
        following = true;
    }
    kept = first(kept, TEXT_CHARS);
    return kept.empty() ? ContentEvidence{"no_text", ""} : ContentEvidence{status, kept};
}
