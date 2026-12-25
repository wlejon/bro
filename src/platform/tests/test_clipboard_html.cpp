// bro_clipboard_html_test: markup as it goes on each system's clipboard and
// comes off it (platform/clipboard_html.h). Touches no clipboard.

#include "platform/clipboard_html.h"

#include <cstdio>
#include <cstdlib>

using namespace bro::platform;

static int gFailures = 0;

static void expect(const char* what, const std::string& got, const std::string& want)
{
    if (got == want) return;
    std::fprintf(stderr, "FAIL %s: got \"%s\", want \"%s\"\n", what, got.c_str(), want.c_str());
    ++gFailures;
}

static std::vector<uint8_t> bytes(const std::string& s) { return {s.begin(), s.end()}; }

// The part of `block` between two offsets its header names, as another program
// reads it.
static std::string between(const std::string& block, const char* from, const char* to)
{
    const auto at = [&](const char* key) {
        return static_cast<size_t>(std::atoll(block.c_str() + block.find(key) + std::string(key).size()));
    };
    return block.substr(at(from), at(to) - at(from));
}

int main()
{
    // Offsets are in bytes: a letter outside ASCII is more than one.
    const std::string markup = "<b>caf\xC3\xA9</b> \xF0\x9F\x8E\x84";
    const std::string block = htmlFormatOf(markup);
    expect("the fragment by its offsets", between(block, "StartFragment:", "EndFragment:"), markup);
    expect("the document by its offsets", between(block, "StartHTML:", "EndHTML:"),
           "<html><body>\r\n<!--StartFragment-->" + markup + "<!--EndFragment-->\r\n</body></html>");
    expect("there and back", htmlFormatFragment(bytes(block)), markup);
    expect("a block longer than its text", htmlFormatFragment(bytes(block + std::string(5, '\0'))), markup);

    expect("offsets past the end: all the markup",
           htmlFormatFragment(bytes("Version:0.9\r\nStartFragment:10\r\nEndFragment:99999\r\n<p>a</p>")), "<p>a</p>");
    expect("no header", htmlFormatFragment(bytes("<p>a</p>")), "<p>a</p>");
    expect("a header's words in the text are not the header",
           htmlFormatFragment(bytes("<p>StartFragment:0 EndFragment:2</p>")), "<p>StartFragment:0 EndFragment:2</p>");
    expect("nothing", htmlFormatFragment({}), "");

    expect("offered with its encoding", markupOffered(markup), "<meta charset=\"utf-8\">" + markup);
    expect("and received without", markupReceived(bytes(markupOffered(markup))), markup);
    expect("UTF-16, little end first",
           markupReceived({0xFF, 0xFE, 'a', 0, 0xE9, 0, 0x3C, 0xD8, 0x84, 0xDF, 0, 0, 'x', 0}), "a\xC3\xA9\xF0\x9F\x8E\x84");
    expect("UTF-16, big end first", markupReceived({0xFE, 0xFF, 0, 'a', 0x20, 0xAC}), "a\xE2\x82\xAC");
    expect("half a pair", markupReceived({0xFF, 0xFE, 0x3C, 0xD8}), "\xEF\xBF\xBD");
    expect("a byte order mark", markupReceived(bytes("\xEF\xBB\xBF<i>a</i>")), "<i>a</i>");

    if (gFailures == 0) std::printf("bro_clipboard_html_test: all passed\n");
    return gFailures == 0 ? 0 : 1;
}
