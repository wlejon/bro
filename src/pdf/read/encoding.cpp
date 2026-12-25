#include "pdf/read/encoding.h"

#include <cstdint>
#include <unordered_map>

namespace bro::pdf::read {

namespace {

// The Adobe Glyph List as far as text goes: names, then what they stand for.
// Of several names for a character the first is the one its glyph is sought by.
constexpr std::string_view kNames =
    "space 20 exclam 21 quotedbl 22 numbersign 23 dollar 24 percent 25 ampersand 26 quotesingle 27 parenleft 28 parenright 29 asterisk 2A "
    "plus 2B comma 2C hyphen 2D period 2E slash 2F zero 30 one 31 two 32 three 33 four 34 five 35 six 36 seven 37 eight 38 nine 39 colon 3A "
    "semicolon 3B less 3C equal 3D greater 3E question 3F at 40 A 41 B 42 C 43 D 44 E 45 F 46 G 47 H 48 I 49 J 4A K 4B L 4C M 4D N 4E O 4F P 50 "
    "Q 51 R 52 S 53 T 54 U 55 V 56 W 57 X 58 Y 59 Z 5A bracketleft 5B backslash 5C bracketright 5D asciicircum 5E underscore 5F grave 60 a 61 "
    "b 62 c 63 d 64 e 65 f 66 g 67 h 68 i 69 j 6A k 6B l 6C m 6D n 6E o 6F p 70 q 71 r 72 s 73 t 74 u 75 v 76 w 77 x 78 y 79 z 7A braceleft 7B "
    "bar 7C braceright 7D asciitilde 7E exclamdown A1 cent A2 sterling A3 currency A4 yen A5 brokenbar A6 section A7 dieresis A8 copyright A9 "
    "ordfeminine AA guillemotleft AB logicalnot AC registered AE macron AF degree B0 plusminus B1 twosuperior B2 threesuperior B3 acute B4 "
    "mu B5 paragraph B6 periodcentered B7 cedilla B8 onesuperior B9 ordmasculine BA guillemotright BB onequarter BC onehalf BD threequarters BE "
    "questiondown BF Agrave C0 Aacute C1 Acircumflex C2 Atilde C3 Adieresis C4 Aring C5 AE C6 Ccedilla C7 Egrave C8 Eacute C9 Ecircumflex CA "
    "Edieresis CB Igrave CC Iacute CD Icircumflex CE Idieresis CF Eth D0 Ntilde D1 Ograve D2 Oacute D3 Ocircumflex D4 Otilde D5 Odieresis D6 "
    "multiply D7 Oslash D8 Ugrave D9 Uacute DA Ucircumflex DB Udieresis DC Yacute DD Thorn DE germandbls DF agrave E0 aacute E1 acircumflex E2 "
    "atilde E3 adieresis E4 aring E5 ae E6 ccedilla E7 egrave E8 eacute E9 ecircumflex EA edieresis EB igrave EC iacute ED icircumflex EE "
    "idieresis EF eth F0 ntilde F1 ograve F2 oacute F3 ocircumflex F4 otilde F5 odieresis F6 divide F7 oslash F8 ugrave F9 uacute FA "
    "ucircumflex FB udieresis FC yacute FD thorn FE ydieresis FF Amacron 100 amacron 101 Abreve 102 abreve 103 Aogonek 104 aogonek 105 "
    "Cacute 106 cacute 107 Ccircumflex 108 ccircumflex 109 Cdotaccent 10A cdotaccent 10B Ccaron 10C ccaron 10D Dcaron 10E dcaron 10F Dcroat 110 "
    "dcroat 111 Emacron 112 emacron 113 Ebreve 114 ebreve 115 Edotaccent 116 edotaccent 117 Eogonek 118 eogonek 119 Ecaron 11A ecaron 11B "
    "Gcircumflex 11C gcircumflex 11D Gbreve 11E gbreve 11F Gdotaccent 120 gdotaccent 121 Gcommaaccent 122 gcommaaccent 123 Hcircumflex 124 "
    "hcircumflex 125 Hbar 126 hbar 127 Itilde 128 itilde 129 Imacron 12A imacron 12B Ibreve 12C ibreve 12D Iogonek 12E iogonek 12F "
    "Idotaccent 130 dotlessi 131 IJ 132 ij 133 Jcircumflex 134 jcircumflex 135 Kcommaaccent 136 kcommaaccent 137 kgreenlandic 138 Lacute 139 "
    "lacute 13A Lcommaaccent 13B lcommaaccent 13C Lcaron 13D lcaron 13E Ldot 13F ldot 140 Lslash 141 lslash 142 Nacute 143 nacute 144 "
    "Ncommaaccent 145 ncommaaccent 146 Ncaron 147 ncaron 148 napostrophe 149 Eng 14A eng 14B Omacron 14C omacron 14D Obreve 14E obreve 14F "
    "Ohungarumlaut 150 ohungarumlaut 151 OE 152 oe 153 Racute 154 racute 155 Rcommaaccent 156 rcommaaccent 157 Rcaron 158 rcaron 159 Sacute 15A "
    "sacute 15B Scircumflex 15C scircumflex 15D Scedilla 15E scedilla 15F Scaron 160 scaron 161 Tcaron 164 tcaron 165 Tbar 166 tbar 167 "
    "Utilde 168 utilde 169 Umacron 16A umacron 16B Ubreve 16C ubreve 16D Uring 16E uring 16F Uhungarumlaut 170 uhungarumlaut 171 Uogonek 172 "
    "uogonek 173 Wcircumflex 174 wcircumflex 175 Ycircumflex 176 ycircumflex 177 Ydieresis 178 Zacute 179 zacute 17A Zdotaccent 17B "
    "zdotaccent 17C Zcaron 17D zcaron 17E longs 17F florin 192 Ohorn 1A0 ohorn 1A1 Uhorn 1AF uhorn 1B0 Scommaaccent 218 scommaaccent 219 "
    "Tcommaaccent 21A tcommaaccent 21B dotlessj 237 circumflex 2C6 caron 2C7 breve 2D8 dotaccent 2D9 ring 2DA ogonek 2DB tilde 2DC "
    "hungarumlaut 2DD gravecomb 300 acutecomb 301 tildecomb 303 tonos 384 dieresistonos 385 Alphatonos 386 anoteleia 387 Epsilontonos 388 "
    "Etatonos 389 Iotatonos 38A Omicrontonos 38C Upsilontonos 38E Omegatonos 38F iotadieresistonos 390 Alpha 391 Beta 392 Gamma 393 Delta 394 "
    "Epsilon 395 Zeta 396 Eta 397 Theta 398 Iota 399 Kappa 39A Lambda 39B Mu 39C Nu 39D Xi 39E Omicron 39F Pi 3A0 Rho 3A1 Sigma 3A3 Tau 3A4 "
    "Upsilon 3A5 Phi 3A6 Chi 3A7 Psi 3A8 Omega 3A9 Iotadieresis 3AA Upsilondieresis 3AB alphatonos 3AC epsilontonos 3AD etatonos 3AE "
    "iotatonos 3AF upsilondieresistonos 3B0 alpha 3B1 beta 3B2 gamma 3B3 delta 3B4 epsilon 3B5 zeta 3B6 eta 3B7 theta 3B8 iota 3B9 kappa 3BA "
    "lambda 3BB mugreek 3BC nu 3BD xi 3BE omicron 3BF pi 3C0 rho 3C1 sigma1 3C2 sigma 3C3 tau 3C4 upsilon 3C5 phi 3C6 chi 3C7 psi 3C8 omega 3C9 "
    "iotadieresis 3CA upsilondieresis 3CB omicrontonos 3CC upsilontonos 3CD omegatonos 3CE theta1 3D1 Upsilon1 3D2 phi1 3D5 omega1 3D6 "
    "afii10023 401 afii10051 402 afii10052 403 afii10053 404 afii10054 405 afii10055 406 afii10056 407 afii10057 408 afii10058 409 afii10059 40A "
    "afii10060 40B afii10061 40C afii10062 40E afii10145 40F afii10017 410 afii10018 411 afii10019 412 afii10020 413 afii10021 414 afii10022 415 "
    "afii10024 416 afii10025 417 afii10026 418 afii10027 419 afii10028 41A afii10029 41B afii10030 41C afii10031 41D afii10032 41E afii10033 41F "
    "afii10034 420 afii10035 421 afii10036 422 afii10037 423 afii10038 424 afii10039 425 afii10040 426 afii10041 427 afii10042 428 afii10043 429 "
    "afii10044 42A afii10045 42B afii10046 42C afii10047 42D afii10048 42E afii10049 42F afii10065 430 afii10066 431 afii10067 432 afii10068 433 "
    "afii10069 434 afii10070 435 afii10072 436 afii10073 437 afii10074 438 afii10075 439 afii10076 43A afii10077 43B afii10078 43C afii10079 43D "
    "afii10080 43E afii10081 43F afii10082 440 afii10083 441 afii10084 442 afii10085 443 afii10086 444 afii10087 445 afii10088 446 afii10089 447 "
    "afii10090 448 afii10091 449 afii10092 44A afii10093 44B afii10094 44C afii10095 44D afii10096 44E afii10097 44F afii10071 451 afii10099 452 "
    "afii10100 453 afii10101 454 afii10102 455 afii10103 456 afii10104 457 afii10105 458 afii10106 459 afii10107 45A afii10108 45B afii10109 45C "
    "afii10110 45E afii10193 45F Wgrave 1E80 wgrave 1E81 Wacute 1E82 wacute 1E83 Wdieresis 1E84 wdieresis 1E85 Ygrave 1EF2 ygrave 1EF3 "
    "endash 2013 emdash 2014 afii00208 2015 underscoredbl 2017 quoteleft 2018 quoteright 2019 quotesinglbase 201A quotereversed 201B "
    "quotedblleft 201C quotedblright 201D quotedblbase 201E dagger 2020 daggerdbl 2021 bullet 2022 onedotenleader 2024 twodotenleader 2025 "
    "ellipsis 2026 perthousand 2030 minute 2032 second 2033 guilsinglleft 2039 guilsinglright 203A exclamdbl 203C fraction 2044 "
    "zerosuperior 2070 foursuperior 2074 fivesuperior 2075 sixsuperior 2076 sevensuperior 2077 eightsuperior 2078 ninesuperior 2079 "
    "parenleftsuperior 207D parenrightsuperior 207E nsuperior 207F zeroinferior 2080 oneinferior 2081 twoinferior 2082 threeinferior 2083 "
    "fourinferior 2084 fiveinferior 2085 sixinferior 2086 seveninferior 2087 eightinferior 2088 nineinferior 2089 parenleftinferior 208D "
    "parenrightinferior 208E colonmonetary 20A1 franc 20A3 lira 20A4 peseta 20A7 dong 20AB Euro 20AC Ifraktur 2111 afii61289 2113 "
    "afii61352 2116 weierstrass 2118 Rfraktur 211C prescription 211E trademark 2122 estimated 212E aleph 2135 onethird 2153 twothirds 2154 "
    "oneeighth 215B threeeighths 215C fiveeighths 215D seveneighths 215E arrowleft 2190 arrowup 2191 arrowright 2192 arrowdown 2193 "
    "arrowboth 2194 arrowupdn 2195 carriagereturn 21B5 arrowdblleft 21D0 arrowdblup 21D1 arrowdblright 21D2 arrowdbldown 21D3 "
    "arrowdblboth 21D4 universal 2200 partialdiff 2202 existential 2203 emptyset 2205 gradient 2207 element 2208 notelement 2209 "
    "suchthat 220B product 220F summation 2211 minus 2212 asteriskmath 2217 radical 221A proportional 221D infinity 221E orthogonal 221F "
    "angle 2220 logicaland 2227 logicalor 2228 intersection 2229 union 222A integral 222B therefore 2234 similar 223C congruent 2245 "
    "approxequal 2248 notequal 2260 equivalence 2261 lessequal 2264 greaterequal 2265 propersubset 2282 propersuperset 2283 notsubset 2284 "
    "reflexsubset 2286 reflexsuperset 2287 circleplus 2295 circlemultiply 2297 perpendicular 22A5 dotmath 22C5 house 2302 "
    "integraltp 2320 integralbt 2321 angleleft 2329 angleright 232A blacksquare 25A0 filledbox 25A0 H22073 25A1 triagup 25B2 triagdn 25BC "
    "lozenge 25CA circle 25CB H18533 25CF smileface 263A spade 2660 club 2663 heart 2665 diamond 2666 musicalnote 266A "
    "ff FB00 fi FB01 fl FB02 ffi FB03 ffl FB04 "
    // Other names of the same.
    "nbspace A0 nonbreakingspace A0 sfthyphen AD softhyphen AD middot B7 overscore AF mu1 B5 Dslash 110 dmacron 111 Tcedilla 162 tcedilla 163 "
    "Gcedilla 122 gcedilla 123 Kcedilla 136 kcedilla 137 Lcedilla 13B lcedilla 13C Ncedilla 145 ncedilla 146 Rcedilla 156 rcedilla 157 "
    "Cdot 10A cdot 10B Edot 116 edot 117 Gdot 120 gdot 121 Idot 130 Zdot 17B zdot 17C Odblacute 150 odblacute 151 Udblacute 170 udblacute 171 "
    "Ohm 2126 Omegagreek 3A9 Deltagreek 394 increment 2206 euro 20AC euronine 20AC onefraction 2044 bulletoperator 2219 periodinferior 2E "
    "commaaccent 326 quoteleftreversed 201B quotedblleftreversed 201F figuredash 2012 horizontalbar 2015 thinspace 2009 enspace 2002 emspace 2003 "
    "zerowidthspace 200B zerowidthjoiner 200D zerowidthnonjoiner 200C registerserif AE copyrightserif A9 trademarkserif 2122 registersans AE "
    "copyrightsans A9 trademarksans 2122 parenlefttp 239B parenleftex 239C parenleftbt 239D bracketlefttp 23A1 bracketleftex 23A2 "
    "bracketleftbt 23A3 bracelefttp 23A7 braceleftmid 23A8 braceleftbt 23A9 braceex 23AA integralex 23AE parenrighttp 239E parenrightex 239F "
    "parenrightbt 23A0 bracketrighttp 23A4 bracketrightex 23A5 bracketrightbt 23A6 bracerighttp 23AB bracerightmid 23AC bracerightbt 23AD "
    "radicalex 203E arrowvertex 23D0 arrowhorizex 23AF "
    "visiblespace 2423 dotlessjay 237 mapsto 21A6 element1 2208 lessmuch 226A greatermuch 226B similarequal 2243 plusorminus B1 minusplus 2213 "
    "openbullet 25E6 square 25A1 periodcentred B7 slashbig 2F epsilon1 3F5 rho1 3F1 pi1 3D6 ell 2113 planckover2pi 210F star 22C6 "
    "asteriskcentered 2217 bardbl 2016 arrownortheast 2197 arrowsoutheast 2198 arrownorthwest 2196 arrowsouthwest 2199 negationslash 338 "
    "turnstileleft 22A2 turnstileright 22A3 floorleft 230A floorright 230B ceilingleft 2308 ceilingright 2309 latticetop 22A4 "
    "propersubset1 2282 owner 220B triangle 25B3 triangleinv 25BD triangleleft 25C1 triangleright 25B7 dagger1 2020 "
    "summationtext 2211 summationdisplay 2211 producttext 220F productdisplay 220F integraltext 222B integraldisplay 222B "
    "parenleftbig 28 parenrightbig 29 parenleftBig 28 parenrightBig 29 parenleftbigg 28 parenrightbigg 29 parenleftBigg 28 parenrightBigg 29 "
    "bracketleftbig 5B bracketrightbig 5D bracketleftBig 5B bracketrightBig 5D bracketleftbigg 5B bracketrightbigg 5D bracketleftBigg 5B "
    "bracketrightBigg 5D braceleftbig 7B bracerightbig 7D braceleftBig 7B bracerightBig 7D braceleftbigg 7B bracerightbigg 7D "
    "radicalbig 221A radicalBig 221A radicalbigg 221A radicalBigg 221A "
    "zerooldstyle 30 oneoldstyle 31 twooldstyle 32 threeoldstyle 33 fouroldstyle 34 fiveoldstyle 35 sixoldstyle 36 sevenoldstyle 37 "
    "eightoldstyle 38 nineoldstyle 39 st FB06 longst FB05 "
    "alef 5D0 bet 5D1 gimel 5D2 dalet 5D3 he 5D4 vav 5D5 zayin 5D6 het 5D7 tet 5D8 yod 5D9 finalkaf 5DA kaf 5DB lamed 5DC finalmem 5DD mem 5DE "
    "finalnun 5DF nun 5E0 samekh 5E1 ayin 5E2 finalpe 5E3 pe 5E4 finaltsadi 5E5 tsadi 5E6 qof 5E7 resh 5E8 shin 5E9 tav 5EA ";

struct Lists {
    std::unordered_map<std::string_view, char32_t> chars;
    std::unordered_map<char32_t, std::string_view> names;
};

int hexDigit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

const Lists& lists() {
    static const Lists all = [] {
        Lists l;
        for (size_t at = 0; at < kNames.size();) {
            const size_t gap = kNames.find(' ', at), end = kNames.find(' ', gap + 1);
            const std::string_view name = kNames.substr(at, gap - at);
            char32_t c = 0;
            for (size_t i = gap + 1; i < end; ++i) c = c << 4 | static_cast<char32_t>(hexDigit(kNames[i]));
            l.chars.emplace(name, c);
            l.names.emplace(c, name);
            at = end + 1;
        }
        return l;
    }();
    return all;
}

constexpr char16_t kWin80[32] = {0x20AC, 0x2022, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                 0x2039, 0x0152, 0x2022, 0x017D, 0x2022, 0x2022, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x2022, 0x017E, 0x0178};

constexpr char16_t kMac80[128] = {
    0xC4,   0xC5,   0xC7,   0xC9,   0xD1,   0xD6,   0xDC,   0xE1,   0xE0,   0xE2,   0xE4,   0xE3,   0xE5,   0xE7,   0xE9,   0xE8,
    0xEA,   0xEB,   0xED,   0xEC,   0xEE,   0xEF,   0xF1,   0xF3,   0xF2,   0xF4,   0xF6,   0xF5,   0xFA,   0xF9,   0xFB,   0xFC,
    0x2020, 0xB0,   0xA2,   0xA3,   0xA7,   0x2022, 0xB6,   0xDF,   0xAE,   0xA9,   0x2122, 0xB4,   0xA8,   0x2260, 0xC6,   0xD8,
    0x221E, 0xB1,   0x2264, 0x2265, 0xA5,   0xB5,   0x2202, 0x2211, 0x220F, 0x03C0, 0x222B, 0xAA,   0xBA,   0x03A9, 0xE6,   0xF8,
    0xBF,   0xA1,   0xAC,   0x221A, 0x0192, 0x2248, 0x2206, 0xAB,   0xBB,   0x2026, 0x20,   0xC0,   0xC3,   0xD5,   0x0152, 0x0153,
    0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0xF7,   0x25CA, 0xFF,   0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
    0x2021, 0xB7,   0x201A, 0x201E, 0x2030, 0xC2,   0xCA,   0xC1,   0xCB,   0xC8,   0xCD,   0xCE,   0xCF,   0xCC,   0xD3,   0xD4,
    0xF8FF, 0xD2,   0xDA,   0xDB,   0xD9,   0x0131, 0x02C6, 0x02DC, 0xAF,   0x02D8, 0x02D9, 0x02DA, 0xB8,   0x02DD, 0x02DB, 0x02C7};

constexpr char16_t kStandardA0[96] = {
    0,      0xA1,   0xA2,   0xA3,   0x2044, 0xA5,   0x0192, 0xA7,   0xA4,   0x27,   0x201C, 0xAB, 0x2039, 0x203A, 0xFB01, 0xFB02,
    0,      0x2013, 0x2020, 0x2021, 0xB7,   0,      0xB6,   0x2022, 0x201A, 0x201E, 0x201D, 0xBB, 0x2026, 0x2030, 0,      0xBF,
    0,      0x60,   0xB4,   0x02C6, 0x02DC, 0xAF,   0x02D8, 0x02D9, 0xA8,   0,      0x02DA, 0xB8, 0,      0x02DD, 0x02DB, 0x02C7,
    0x2014, 0,      0,      0,      0,      0,      0,      0,      0,      0,      0,      0,    0,      0,      0,      0,
    0,      0xC6,   0,      0xAA,   0,      0,      0,      0,      0x0141, 0xD8,   0x0152, 0xBA, 0,      0,      0,      0,
    0,      0xE6,   0,      0,      0,      0x0131, 0,      0,      0x0142, 0xF8,   0x0153, 0xDF, 0,      0,      0,      0};

constexpr char16_t kSymbol20[96] = {
    0x20,   0x21,   0x2200, 0x23,   0x2203, 0x25,   0x26,   0x220B, 0x28,   0x29,   0x2217, 0x2B,   0x2C,   0x2212, 0x2E,   0x2F,
    0x30,   0x31,   0x32,   0x33,   0x34,   0x35,   0x36,   0x37,   0x38,   0x39,   0x3A,   0x3B,   0x3C,   0x3D,   0x3E,   0x3F,
    0x2245, 0x0391, 0x0392, 0x03A7, 0x0394, 0x0395, 0x03A6, 0x0393, 0x0397, 0x0399, 0x03D1, 0x039A, 0x039B, 0x039C, 0x039D, 0x039F,
    0x03A0, 0x0398, 0x03A1, 0x03A3, 0x03A4, 0x03A5, 0x03C2, 0x03A9, 0x039E, 0x03A8, 0x0396, 0x5B,   0x2234, 0x5D,   0x22A5, 0x5F,
    0x203E, 0x03B1, 0x03B2, 0x03C7, 0x03B4, 0x03B5, 0x03C6, 0x03B3, 0x03B7, 0x03B9, 0x03D5, 0x03BA, 0x03BB, 0x03BC, 0x03BD, 0x03BF,
    0x03C0, 0x03B8, 0x03C1, 0x03C3, 0x03C4, 0x03C5, 0x03D6, 0x03C9, 0x03BE, 0x03C8, 0x03B6, 0x7B,   0x7C,   0x7D,   0x223C, 0};
constexpr char16_t kSymbolA0[96] = {
    0x20AC, 0x03D2, 0x2032, 0x2264, 0x2044, 0x221E, 0x0192, 0x2663, 0x2666, 0x2665, 0x2660, 0x2194, 0x2190, 0x2191, 0x2192, 0x2193,
    0xB0,   0xB1,   0x2033, 0x2265, 0xD7,   0x221D, 0x2202, 0x2022, 0xF7,   0x2260, 0x2261, 0x2248, 0x2026, 0x23D0, 0x23AF, 0x21B5,
    0x2135, 0x2111, 0x211C, 0x2118, 0x2297, 0x2295, 0x2205, 0x2229, 0x222A, 0x2283, 0x2287, 0x2284, 0x2282, 0x2286, 0x2208, 0x2209,
    0x2220, 0x2207, 0xAE,   0xA9,   0x2122, 0x220F, 0x221A, 0x22C5, 0xAC,   0x2227, 0x2228, 0x21D4, 0x21D0, 0x21D1, 0x21D2, 0x21D3,
    0x25CA, 0x2329, 0xAE,   0xA9,   0x2122, 0x2211, 0x239B, 0x239C, 0x239D, 0x23A1, 0x23A2, 0x23A3, 0x23A7, 0x23A8, 0x23A9, 0x23AA,
    0,      0x232A, 0x222B, 0x2320, 0x23AE, 0x2321, 0x239E, 0x239F, 0x23A0, 0x23A4, 0x23A5, 0x23A6, 0x23AB, 0x23AC, 0x23AD, 0};

char32_t dingbat(int c) {
    switch (c) {
    case 0x20: return 0x20;
    case 0x25: return 0x260E;
    case 0x2A: return 0x261B;
    case 0x2B: return 0x261E;
    case 0x48: return 0x2605;
    case 0x6C: return 0x25CF;
    case 0x6E: return 0x25A0;
    case 0x73: return 0x25B2;
    case 0x74: return 0x25BC;
    case 0x75: return 0x25C6;
    case 0x77: return 0x25D7;
    case 0xA8: return 0x2663;
    case 0xA9: return 0x2666;
    case 0xAA: return 0x2665;
    case 0xAB: return 0x2660;
    case 0xD5: return 0x2192;
    case 0xD6: return 0x2194;
    case 0xD7: return 0x2195;
    default: break;
    }
    if (c > 0x20 && c < 0x7F) return static_cast<char32_t>(0x2700 + c - 0x20);
    if (c >= 0xAC && c <= 0xB5) return static_cast<char32_t>(0x2460 + c - 0xAC);
    if (c > 0xA0 && c < 0xFF && c != 0xF0) return static_cast<char32_t>(0x2760 + c - 0xA0);
    return 0;
}

} // namespace

char32_t encodedChar(Encoding e, int c) {
    if (c < 0x20 || c > 0xFF) return 0;
    const size_t i = static_cast<size_t>(c);
    switch (e) {
    case Encoding::WinAnsi: return c == 0x7F ? 0x2022 : c >= 0x80 && c < 0xA0 ? kWin80[i - 0x80] : c == 0xAD ? 0x2D : c == 0xA0 ? 0x20 : static_cast<char32_t>(c);
    case Encoding::MacRoman: return c == 0x7F ? 0 : c >= 0x80 ? kMac80[i - 0x80] : static_cast<char32_t>(c);
    case Encoding::Standard:
        if (c == 0x27) return 0x2019;
        if (c == 0x60) return 0x2018;
        return c < 0x7F ? static_cast<char32_t>(c) : c >= 0xA0 ? kStandardA0[i - 0xA0] : 0;
    case Encoding::MacExpert: return c >= 0x30 && c <= 0x39 ? static_cast<char32_t>(c) : c == 0x20 || c == 0x2C || c == 0x2E ? static_cast<char32_t>(c) : 0;
    case Encoding::Symbol: return c < 0x80 ? kSymbol20[i - 0x20] : c >= 0xA0 ? kSymbolA0[i - 0xA0] : 0;
    case Encoding::Dingbats: return dingbat(c);
    }
    return 0;
}

int macRomanCode(char32_t c) {
    if (c >= 0x20 && c < 0x7F) return static_cast<int>(c);
    for (int i = 0; i < 128; ++i) if (kMac80[i] == c) return 0x80 + i;
    return -1;
}

std::u32string charsOfName(std::string_view name) {
    if (name.empty() || name == ".notdef") return {};
    const Lists& l = lists();
    if (const auto it = l.chars.find(name); it != l.chars.end()) return std::u32string(1, it->second);
    if (const size_t dot = name.find('.'); dot != std::string_view::npos) return dot ? charsOfName(name.substr(0, dot)) : std::u32string();
    if (const size_t bar = name.find('_'); bar != std::string_view::npos && bar && name.size() < 64) {   // a ligature of several
        const std::u32string first = charsOfName(name.substr(0, bar)), rest = charsOfName(name.substr(bar + 1));
        return first.empty() || rest.empty() ? std::u32string() : first + rest;
    }
    const auto hex = [](std::string_view s, char32_t& v) {
        v = 0;
        for (const char c : s) {
            const int d = hexDigit(c);
            if (d < 0) return false;
            v = v << 4 | static_cast<char32_t>(d);
        }
        return !s.empty() && v <= 0x10FFFF && (v < 0xD800 || v > 0xDFFF);
    };
    char32_t v = 0;
    if (name.size() >= 7 && name.substr(0, 3) == "uni" && (name.size() - 3) % 4 == 0) {
        std::u32string out;
        for (size_t i = 3; i < name.size(); i += 4) {
            if (!hex(name.substr(i, 4), v)) return {};
            out.push_back(v);
        }
        return out;
    }
    if (name.size() >= 5 && name.size() <= 7 && name[0] == 'u' && hex(name.substr(1), v)) return std::u32string(1, v);
    return {};
}

std::string_view nameOfChar(char32_t c) {
    const auto it = lists().names.find(c);
    return it == lists().names.end() ? std::string_view() : it->second;
}

} // namespace bro::pdf::read
