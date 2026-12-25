// The macOS clipboard: the general pasteboard, one item with a representation
// per type. A write replaces it whole and cannot be refused by another
// application holding it, so there is nothing to retry.
#include "platform/clipboard.h"
#include "platform/clipboard_html.h"
#include "platform/cocoa/cocoa_backend.h"

#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

namespace bro::platform::cocoa {

namespace {

class CocoaClipboard final : public Clipboard {
public:
    bool setText(const std::string& text) override {
        return setData({{"text/plain", std::vector<uint8_t>(text.begin(), text.end())}});
    }

    bool setData(const std::vector<ClipboardData>& items) override {
        @autoreleasepool {
            NSPasteboardItem* item = [[NSPasteboardItem alloc] init];
            bool ok = true;
            for (const auto& it : items) {
                NSPasteboardType type = typeForMime(it.mimeType);
                NSData* bytes = [NSData dataWithBytes:it.bytes.data() length:it.bytes.size()];
                if (it.mimeType == "text/html") {
                    const std::string html = markupOffered(std::string(it.bytes.begin(), it.bytes.end()));
                    bytes = [NSData dataWithBytes:html.data() length:html.size()];
                }
                ok = type && [item setData:bytes forType:type] && ok;
            }
            NSPasteboard* board = NSPasteboard.generalPasteboard;
            [board clearContents];
            return (!item.types.count || [board writeObjects:@[ item ]]) && ok;
        }
    }

    std::string getText(bool* ok) override {
        @autoreleasepool {
            if (ok) *ok = true;
            return utf8([NSPasteboard.generalPasteboard stringForType:NSPasteboardTypeString]);
        }
    }

    std::optional<std::vector<uint8_t>> getData(const std::string& mimeType) override {
        @autoreleasepool {
            NSPasteboard* board = NSPasteboard.generalPasteboard;
            NSPasteboardType type = typeForMime(mimeType);
            NSData* bytes = type ? [board dataForType:type] : nil;
            // Preview and the older applications copy a picture as TIFF alone.
            if (!bytes && mimeType == "image/png") {
                if (NSData* tiff = [board dataForType:NSPasteboardTypeTIFF])
                    bytes = [[NSBitmapImageRep imageRepWithData:tiff] representationUsingType:NSBitmapImageFileTypePNG
                                                                                   properties:@{}];
            }
            if (!bytes.length) return std::nullopt;
            const auto* p = static_cast<const uint8_t*>(bytes.bytes);
            std::vector<uint8_t> out(p, p + bytes.length);
            if (mimeType == "text/html") {
                const std::string html = markupReceived(out);
                out.assign(html.begin(), html.end());
            }
            return out;
        }
    }

    // macOS has no primary selection.
    bool setPrimaryText(const std::string&) override { return false; }
    std::optional<std::string> getPrimaryText() override { return std::nullopt; }
};

}  // namespace

NSPasteboardType typeForMime(const std::string& mime) {
    if (mime == "text/plain") return NSPasteboardTypeString;
    if (mime == "text/html") return NSPasteboardTypeHTML;
    if (mime == "text/rtf" || mime == "application/rtf") return NSPasteboardTypeRTF;
    return [UTType typeWithMIMEType:nsString(mime)].identifier;
}

Clipboard& clipboard() {
    static CocoaClipboard c;
    return c;
}

}  // namespace bro::platform::cocoa
