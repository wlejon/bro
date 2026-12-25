#pragma once

// The rules checked: which standards each is of, its clause in ISO 19005-2
// (PDF/A-2) and in ISO 14289-1 (PDF/UA-1), and what it asks.

#include <cstddef>
#include <cstdint>
#include <span>

namespace bro::pdf::check {

enum Standard : uint8_t { kA2b = 1, kA2u = 2, kA2a = 4, kUa1 = 8 };

constexpr uint8_t kLevelB = kA2b | kA2u | kA2a, kLevelU = kA2u | kA2a, kLevelA = kA2a;

// X(name, standards, clause of PDF/A-2, clause of PDF/UA-1, what it asks)
#define BRO_PDF_RULES(X)                                                                                                     \
    X(Header, kLevelB, "6.1.2", "", "The file begins with %PDF-1.n on a line of its own, and a comment of four bytes above 127") \
    X(FileId, kLevelB, "6.1.3", "", "The trailer has an ID")                                                                 \
    X(Encrypted, kLevelB, "6.1.3", "", "The file is not encrypted")                                                          \
    X(AfterEnd, kLevelB, "6.1.3", "", "Nothing but one end of line follows the last %%EOF")                                  \
    X(Xref, kLevelB, "6.1.4", "", "The cross-references lead to the objects")                                                \
    X(StreamLength, kLevelB, "6.1.7.1", "", "A stream is as long as its Length says")                                        \
    X(StreamLines, kLevelB, "6.1.7.1", "", "The words stream and endstream stand on lines of their own")                     \
    X(StreamFile, kLevelB, "6.1.7.1", "", "A stream is in the file itself: it has no F, FFilter or FDecodeParms")            \
    X(StreamFilter, kLevelB, "6.1.7.2", "", "Filters are those of ISO 32000-1, without LZWDecode and without encryption")    \
    X(NameText, kLevelB, "6.1.8", "", "Names of fonts, colourants and structure types are UTF-8")                            \
    X(InlineFilter, kLevelB, "6.1.10", "", "Inline images are not LZW-coded or encrypted")                                   \
    X(Permissions, kLevelB, "6.1.12", "", "Permissions are only UR3 and DocMDP")                                             \
    X(Limits, kLevelB, "6.1.13", "", "Numbers, strings, names, nesting and page sizes keep to the limits of a reader")       \
    X(Operators, kLevelB, "6.2.2", "", "Contents have only the operators of ISO 32000-1")                                    \
    X(Resources, kLevelB, "6.2.2", "", "Contents name only what is in resources of their own")                               \
    X(OutputProfile, kLevelB, "6.2.3", "", "Output intents have one valid ICC profile between them, a printer's or a display's") \
    X(IccProfile, kLevelB, "6.2.4.2", "", "An ICCBased colour space has a valid profile with the components it says")        \
    X(DeviceColour, kLevelB, "6.2.4.3", "", "Device colours have an output intent's profile, or a default colour space, to say what they are") \
    X(SpotColour, kLevelB, "6.2.4.4", "", "The spot colours of a DeviceN space are described in its Colorants")              \
    X(GraphicsState, kLevelB, "6.2.5", "", "Graphics states have no transfer functions, halftone phases or named halftones") \
    X(Intent, kLevelB, "6.2.6", "", "Rendering intents are the four of ISO 32000-1")                                         \
    X(ImageKeys, kLevelB, "6.2.8", "", "Images have no Alternates or OPI, and are not interpolated")                         \
    X(Jpeg2000, kLevelB, "6.2.8.3", "", "JPEG 2000 images have 1, 3 or 4 colour channels, of 1 to 38 bits")                  \
    X(FormKeys, kLevelB, "6.2.9", "", "Forms have no OPI, no PostScript and no reference to another file")                   \
    X(Blend, kLevelB, "6.2.10", "", "Blend modes are those of ISO 32000-1")                                                  \
    X(BlendSpace, kLevelB, "6.2.10", "", "A page with transparency says what space it is mixed in, unless an output intent does") \
    X(FontKeys, kLevelB, "6.2.11.2", "", "Fonts have the entries their kind needs")                                          \
    X(CidSystem, kLevelB | kUa1, "6.2.11.3.1", "7.21.3.1", "A font's character collection is that of its character map")     \
    X(CidToGid, kLevelB | kUa1, "6.2.11.3.2", "7.21.3.2", "An embedded CIDFontType2 has a CIDToGIDMap")                      \
    X(CharacterMap, kLevelB | kUa1, "6.2.11.3.3", "7.21.3.3", "Character maps are predefined or embedded")                   \
    X(FontFile, kLevelB | kUa1, "6.2.11.4.1", "7.21.4.1", "Fonts that draw are embedded")                                    \
    X(GlyphThere, kLevelB | kUa1, "6.2.11.4.1", "7.21.4.1", "Embedded fonts have every glyph that is shown")                 \
    X(Widths, kLevelB | kUa1, "6.2.11.5", "7.21.5", "Widths are those of the embedded font")                                 \
    X(TrueTypeEncoding, kLevelB | kUa1, "6.2.11.6", "7.21.6", "TrueType fonts with letters are in MacRoman or WinAnsi; symbolic ones have no Encoding") \
    X(ToUnicode, kLevelU | kUa1, "6.2.11.7.2", "7.21.7", "Every character shown has its Unicode value")                      \
    X(NoGlyph, kLevelB | kUa1, "6.2.11.8", "7.21.8", "No text shows the .notdef glyph")                                      \
    X(AnnotationKind, kLevelB, "6.3.1", "", "Annotations are of the kinds of ISO 32000-1, and no 3D, Sound, Screen or Movie") \
    X(AnnotationFlags, kLevelB, "6.3.2", "", "Annotations are printed and are not hidden")                                   \
    X(AnnotationLook, kLevelB, "6.3.3", "", "Annotations say how they look, in one way")                                     \
    X(FieldActions, kLevelB, "6.4.1", "", "Form fields have no actions")                                                     \
    X(FieldLook, kLevelB, "6.4.1", "", "How a form looks is not left to the reader (NeedAppearances)")                       \
    X(Xfa, kLevelB, "6.4.2", "", "There is no XFA form")                                                                     \
    X(Action, kLevelB, "6.5.1", "", "Actions only lead to places, pages, addresses and articles, or send a form")            \
    X(Trigger, kLevelB, "6.5.2", "", "The document and its pages have no additional actions")                                \
    X(Metadata, kLevelB | kUa1, "6.6.2.1", "7.1", "The document has XMP metadata that is well formed")                       \
    X(MetadataSchema, kLevelB, "6.6.2.3", "", "Metadata of a kind that is not predefined is described in an extension schema") \
    X(ArchiveClaim, kLevelB, "6.6.4", "", "The metadata says which part and level of PDF/A it is")                           \
    X(Marked, kLevelA | kUa1, "6.7.2.2", "6.2", "The document says it is tagged (MarkInfo)")                                 \
    X(StructureTree, kLevelA | kUa1, "6.7.3.3", "7.1", "The document has a structure tree")                                  \
    X(StructureType, kLevelA | kUa1, "6.7.3.4", "7.1", "Structure types are the standard ones, or mapped to one")            \
    X(LanguageCode, kLevelA | kUa1, "6.7.4", "7.2", "Languages are given as RFC 3066 has them")                              \
    X(FileNames, kLevelB | kUa1, "6.8", "7.11", "Files within the document have F and UF")                                   \
    X(LayerNames, kLevelB | kUa1, "6.9", "7.10", "Sets of layers have a Name, and none that changes them by itself (AS)")    \
    X(Presentations, kLevelB, "6.10", "", "There are no alternate presentations or presentation steps")                      \
    X(Requirements, kLevelB, "6.11", "", "The document has no Requirements")                                                 \
    X(AccessClaim, kUa1, "", "5", "The metadata says that it is PDF/UA-1")                                                   \
    X(Tagged, kUa1, "", "7.1", "All that is drawn is in the structure, or marked as decoration")                             \
    X(TaggedApart, kUa1, "", "7.1", "Decoration is not within what is in the structure, nor the other way round")            \
    X(Suspects, kUa1, "", "7.1", "No tags are said to be suspect")                                                           \
    X(StandardTypes, kUa1, "", "7.1", "Standard structure types are not mapped to others")                                   \
    X(Title, kUa1, "", "7.1", "The metadata has the document's title (dc:title)")                                            \
    X(ShowTitle, kUa1, "", "7.1", "The title is what the window shows (DisplayDocTitle)")                                    \
    X(Language, kUa1, "", "7.2", "The language of all text can be told")                                                     \
    X(TableParts, kUa1, "", "7.2", "Tables are made of rows, and rows of cells")                                             \
    X(ListParts, kUa1, "", "7.2", "Lists are made of items, and items of labels and bodies")                                 \
    X(FigureText, kUa1, "", "7.3", "Figures have text that stands for them")                                                 \
    X(HeadingOrder, kUa1, "", "7.4.2", "Headings begin at H1 and skip no level on the way down")                             \
    X(HeadingKinds, kUa1, "", "7.4.4", "Headings are all numbered, or all H")                                                \
    X(HeaderCells, kUa1, "", "7.5", "Header cells say what they are the heads of")                                           \
    X(FormulaText, kUa1, "", "7.7", "Formulas have text that stands for them")                                               \
    X(NoteId, kUa1, "", "7.9", "Notes have an ID that no other has")                                                         \
    X(DynamicForm, kUa1, "", "7.15", "There is no dynamic XFA form")                                                         \
    X(Security, kUa1, "", "7.16", "Encryption does not keep the text from assistive technology")                             \
    X(AnnotationTagged, kUa1, "", "7.18.1", "Annotations are in the structure")                                              \
    X(AnnotationText, kUa1, "", "7.18.1", "Annotations have text that says what they are")                                   \
    X(FieldName, kUa1, "", "7.18.1", "Form fields have a name to be read (TU)")                                              \
    X(TrapNet, kUa1, "", "7.18.2", "There are no TrapNet annotations")                                                       \
    X(TabOrder, kUa1, "", "7.18.3", "Pages with annotations are gone through in the order of the structure")                 \
    X(WidgetTagged, kUa1, "", "7.18.4", "Form fields are in Form elements")                                                  \
    X(LinkTagged, kUa1, "", "7.18.5", "Links are in Link elements")                                                          \
    X(LinkText, kUa1, "", "7.18.5", "Links say where they lead (Contents)")                                                  \
    X(ReferenceForm, kUa1, "", "7.20", "No form stands for another file's page")                                             \
    X(FormOnce, kUa1, "", "7.20", "A form with structure in it is drawn once")

enum class R : uint8_t {
#define X(name, standards, a, ua, text) name,
    BRO_PDF_RULES(X)
#undef X
};

struct Rule {
    uint8_t standards;
    const char* archive;   // its clause, or ""
    const char* access;
    const char* text;
};

/// All of them, in the order of R.
std::span<const Rule> rules();

} // namespace bro::pdf::check
