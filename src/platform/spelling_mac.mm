// spelling.h on macOS: AppKit's shared spell checker.
#include "platform/spelling.h"

#import <AppKit/AppKit.h>

#include <algorithm>

namespace bro::platform::spelling {

namespace {

NSString* text(const std::string& s) { return [NSString stringWithUTF8String:s.c_str()] ?: @""; }

// AppKit's name for the language ("en_GB"), or nil when it has none of that tag.
NSString* named(const std::string& language) {
    NSString* want = [text(language) stringByReplacingOccurrencesOfString:@"-" withString:@"_"];
    for (NSString* has in NSSpellChecker.sharedSpellChecker.availableLanguages)
        if ([has caseInsensitiveCompare:want] == NSOrderedSame) return has;
    return nil;
}

// The next word it does not know, from `from` on; its length is 0 when there is none.
NSRange nextWrong(NSString* words, NSUInteger from, NSString* language) {
    return [NSSpellChecker.sharedSpellChecker checkSpellingOfString:words
                                                         startingAt:static_cast<NSInteger>(from)
                                                           language:language
                                                               wrap:NO
                                             inSpellDocumentWithTag:0
                                                          wordCount:nullptr];
}

}  // namespace

std::vector<std::string> languages() {
    std::vector<std::string> out;
    @autoreleasepool {
        for (NSString* has in NSSpellChecker.sharedSpellChecker.availableLanguages)
            out.emplace_back([has stringByReplacingOccurrencesOfString:@"_" withString:@"-"].UTF8String);
    }
    return out;
}

std::vector<std::string> wrong(const std::vector<std::string>& words, const std::string& language) {
    std::vector<std::string> out;
    @autoreleasepool {
        NSString* tag = named(language);
        if (!tag) return out;
        // Each call goes to another process with all of its text, so they are
        // asked about some hundred at a time, a word on each line, and what is
        // wrong is the word it lies in.
        constexpr size_t kAtOnce = 200;
        std::vector<NSUInteger> ends;
        for (size_t first = 0; first < words.size(); first += kAtOnce) {
            const size_t count = std::min(kAtOnce, words.size() - first);
            NSMutableString* lines = [NSMutableString string];
            ends.clear();
            for (size_t i = 0; i < count; ++i) {
                [lines appendString:text(words[first + i])];
                ends.push_back(lines.length);
                [lines appendString:@"\n"];
            }
            for (size_t word = 0; word < count;) {
                // From the line's end before it: a word that begins just where
                // the asking does is passed over.
                const NSUInteger from = word ? ends[word - 1] : 0;
                const NSRange at = nextWrong(lines, from, tag);
                if (!at.length || at.location < from) break;
                while (word < count && ends[word] <= at.location) ++word;
                if (word < count) out.push_back(words[first + word++]);
            }
        }
    }
    return out;
}

std::vector<std::string> suggest(const std::string& word, const std::string& language) {
    std::vector<std::string> out;
    @autoreleasepool {
        NSString* tag = named(language);
        if (!tag) return out;
        NSString* s = text(word);
        const NSRange all = NSMakeRange(0, s.length);
        NSSpellChecker* checker = NSSpellChecker.sharedSpellChecker;
        // What it would put right by itself comes first.
        if (NSString* right = [checker correctionForWordRange:all inString:s language:tag inSpellDocumentWithTag:0])
            out.emplace_back(right.UTF8String);
        for (NSString* guess in [checker guessesForWordRange:all inString:s language:tag inSpellDocumentWithTag:0])
            if (out.empty() || out.front() != guess.UTF8String) out.emplace_back(guess.UTF8String);
    }
    return out;
}

}  // namespace bro::platform::spelling
