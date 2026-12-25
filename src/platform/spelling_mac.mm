// spelling.h on macOS: AppKit's shared spell checker.
#include "platform/spelling.h"

#import <AppKit/AppKit.h>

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

bool isWrong(NSString* word, NSString* language) {
    const NSRange at = [NSSpellChecker.sharedSpellChecker checkSpellingOfString:word
                                                                     startingAt:0
                                                                       language:language
                                                                           wrap:NO
                                                         inSpellDocumentWithTag:0
                                                                      wordCount:nullptr];
    return at.length > 0;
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
        for (const std::string& word : words)
            if (isWrong(text(word), tag)) out.push_back(word);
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
