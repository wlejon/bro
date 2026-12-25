#include "pdf/edit/sign.h"

#include "pdf/edit/annotations.h"
#include "pdf/edit/save.h"
#include "pdf/edit/typeset.h"
#include "pdf/read/info.h"
#include "pdf/write/content.h"
#include "pdf/write/doc.h"

#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/cms.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <openssl/pem.h>
#include <openssl/pkcs12.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unordered_set>

namespace bro::pdf::edit {

namespace {

template <auto Free> struct Freed {
    template <class T> void operator()(T* p) const { Free(p); }
};
struct FreedChain {
    void operator()(STACK_OF(X509)* p) const { sk_X509_pop_free(p, X509_free); }
};
using Bio = std::unique_ptr<BIO, Freed<BIO_free_all>>;
using Cms = std::unique_ptr<CMS_ContentInfo, Freed<CMS_ContentInfo_free>>;
using Certificate = std::unique_ptr<X509, Freed<X509_free>>;
using Key = std::unique_ptr<EVP_PKEY, Freed<EVP_PKEY_free>>;
using Chain = std::unique_ptr<STACK_OF(X509), FreedChain>;
using Pkcs12 = std::unique_ptr<PKCS12, Freed<PKCS12_free>>;
using Big = std::unique_ptr<BIGNUM, Freed<BN_free>>;
using Extension = std::unique_ptr<X509_EXTENSION, Freed<X509_EXTENSION_free>>;

constexpr const char* kPlaces = "0 9999999999 9999999999 9999999999";   // of the signed bytes, until they are known

/// The reason OpenSSL gives, or `other`. Forgets it.
std::string reason(const char* other) {
    const char* why = ERR_reason_error_string(ERR_peek_last_error());
    const std::string out = why ? why : other;
    ERR_clear_error();
    return out;
}

Bio reading(const std::string& s) { return Bio(BIO_new_mem_buf(s.data(), static_cast<int>(s.size()))); }

// ---- Who signs -------------------------------------------------------------

struct Identity {
    Key key;
    Certificate certificate;
    Chain others;   // that lead from it to its authority
};

Identity fromPem(const SignOptions& o) {
    Identity id;
    const std::string& keys = o.key.empty() ? o.certificate : o.key;
    const Bio k = reading(keys);
    // Without a function of ours the last argument is the password; "" keeps it from asking for one.
    id.key.reset(PEM_read_bio_PrivateKey(k.get(), nullptr, nullptr, const_cast<char*>(o.password.c_str())));
    if (!id.key) {
        const bool sealed = keys.find("ENCRYPTED") != std::string::npos;
        ERR_clear_error();
        throw Refused{sealed ? "the key cannot be opened: the password is wrong" : "there is no key with the certificate"};
    }
    id.others.reset(sk_X509_new_null());
    const Bio c = reading(o.certificate);
    while (X509* const next = PEM_read_bio_X509(c.get(), nullptr, nullptr, const_cast<char*>(""))) {
        if (!id.certificate && X509_check_private_key(next, id.key.get()) == 1) id.certificate.reset(next);
        else if (!sk_X509_push(id.others.get(), next)) X509_free(next);
    }
    ERR_clear_error();
    return id;
}

Identity fromPkcs12(const SignOptions& o) {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(o.certificate.data());
    const Pkcs12 file(d2i_PKCS12(nullptr, &p, static_cast<long>(o.certificate.size())));
    if (!file) {
        ERR_clear_error();
        throw Refused{"the certificate is neither a PKCS #12 file nor PEM"};
    }
    EVP_PKEY* key = nullptr;
    X509* certificate = nullptr;
    STACK_OF(X509)* others = nullptr;
    if (!PKCS12_parse(file.get(), o.password.c_str(), &key, &certificate, &others)) {
        bool wrong = false, old = false;
        while (const unsigned long e = ERR_get_error()) {
            wrong = wrong || (ERR_GET_LIB(e) == ERR_LIB_PKCS12 && ERR_GET_REASON(e) == PKCS12_R_MAC_VERIFY_FAILURE);
            old = old || ERR_GET_REASON(e) == ERR_R_UNSUPPORTED;
        }
        throw Refused{wrong ? "the certificate's file cannot be opened: the password is wrong"
                      : old ? "the certificate's file is sealed with a cipher that is no longer in use: export it again, with AES"
                            : "the certificate's file cannot be read"};
    }
    Identity id;
    id.key.reset(key);
    id.certificate.reset(certificate);
    id.others.reset(others);
    if (!id.key) throw Refused{"there is no key with the certificate"};
    return id;
}

Identity identityOf(const SignOptions& o) {
    if (o.certificate.empty()) throw Refused{"a certificate is needed"};
    if (o.certificate.size() > (1u << 24) || o.key.size() > (1u << 24)) throw Refused{"the certificate's file is too large to be one"};
    ERR_clear_error();
    Identity id = o.certificate.find("-----BEGIN ") != std::string::npos ? fromPem(o) : fromPkcs12(o);
    if (!id.certificate) throw Refused{"none of the certificates is the key's"};
    if (X509_cmp_current_time(X509_get0_notAfter(id.certificate.get())) < 0) throw Refused{"the certificate is no longer valid"};
    if (X509_cmp_current_time(X509_get0_notBefore(id.certificate.get())) > 0) throw Refused{"the certificate is not valid yet"};
    return id;
}

std::string commonName(X509* certificate) {
    const X509_NAME* const name = X509_get_subject_name(certificate);
    const int at = X509_NAME_get_index_by_NID(name, NID_commonName, -1);
    if (at < 0) return "";
    unsigned char* text = nullptr;
    const int n = ASN1_STRING_to_UTF8(&text, X509_NAME_ENTRY_get_data(X509_NAME_get_entry(name, at)));
    if (n < 0) return "";
    const std::string out(reinterpret_cast<char*>(text), static_cast<size_t>(n));
    OPENSSL_free(text);
    return out;
}

size_t sizeOf(const Identity& id) {
    size_t n = static_cast<size_t>(std::max(i2d_X509(id.certificate.get(), nullptr), 0));
    for (int i = 0; id.others && i < sk_X509_num(id.others.get()); ++i) n += static_cast<size_t>(std::max(i2d_X509(sk_X509_value(id.others.get(), i), nullptr), 0));
    return n;
}

/// The signature over `data`, which it does not hold.
std::string signatureOver(const std::string& data, const Identity& id) {
    if (data.size() > size_t{1} << 30) throw Refused{"the file is too large to be signed"};
    constexpr unsigned int kHow = CMS_PARTIAL | CMS_BINARY | CMS_DETACHED | CMS_NOSMIMECAP;
    const Bio over = reading(data);
    const Cms cms(CMS_sign(nullptr, nullptr, id.others.get(), nullptr, kHow));
    if (!over || !cms || !CMS_add1_signer(cms.get(), id.certificate.get(), id.key.get(), EVP_sha256(), kHow | CMS_CADES) ||
        CMS_final(cms.get(), over.get(), nullptr, CMS_BINARY | CMS_DETACHED) != 1)
        throw Refused{"it cannot be signed with this key: " + reason("it is of a kind that does not sign")};
    unsigned char* der = nullptr;
    const int n = i2d_CMS_ContentInfo(cms.get(), &der);
    if (n <= 0) throw Refused{"it cannot be signed with this key: " + reason("the signature cannot be written")};
    const std::string out(reinterpret_cast<char*>(der), static_cast<size_t>(n));
    OPENSSL_free(der);
    return out;
}

// ---- Where -----------------------------------------------------------------

struct Place {
    int num = 0;            // of the field that is there; 0 for a new one
    int page = 0;
    gfx::Rect box;          // from the page's top left
    std::string name;       // of a new one
};

void namesOf(Document& doc, const Object& raw, const std::string& prefix, bool sign, const std::string& wanted, Place& out, std::unordered_set<std::string>& all,
             std::unordered_set<int>& seen, int depth) {
    if (!raw.isRef() || depth > 32 || all.size() > 50'000 || doc.budget.spent() || !seen.insert(raw.ref().num).second) return;
    const Object node = doc.resolve(raw);
    std::string name = prefix;
    if (node.dict().has("T")) name += (prefix.empty() ? "" : ".") + read::textString(doc.at(node, "T").text());
    if (node.dict().has("FT")) sign = doc.at(node, "FT").isName("Sig");
    if (node.dict().has("T")) all.insert(name);
    if (!wanted.empty() && name == wanted && !out.num) {
        if (!sign) throw Refused{"the field \"" + name + "\" is not one for a signature"};
        if (doc.at(node, "V").isDict()) throw Refused{"the field \"" + name + "\" is signed already"};
        out.num = raw.ref().num;
        return;
    }
    const Object kids = doc.at(node, "Kids");
    for (const Object& k : kids.items()) namesOf(doc, k, name, sign, wanted, out, all, seen, depth + 1);
}

Place placeOf(Document& doc, const SignOptions& o) {
    Place out;
    std::unordered_set<std::string> names;
    std::unordered_set<int> seen;
    const Object fields = doc.at(formOf(doc), "Fields");
    for (const Object& f : fields.items()) namesOf(doc, f, "", false, o.field, out, names, seen, 0);
    const std::vector<Page>& pages = doc.pages();
    if (out.num) {
        const std::vector<double> r = doc.numbers(doc.load({out.num, 0}).dict()["Rect"]);
        for (size_t i = 0; i < pages.size() && r.size() >= 4; ++i) {
            const Object annots = doc.at(pages[i].dict, "Annots");
            if (std::none_of(annots.items().begin(), annots.items().end(), [&](const Object& a) { return a.ref().num == out.num; })) continue;
            const auto f = [&](size_t k) { return static_cast<float>(std::clamp(r[k], -1e6, 1e6)); };
            out.page = static_cast<int>(i);
            out.box = pages[i].toTopLeft().map(gfx::Rect{f(0), f(1), f(2), f(3)}.sorted());
            break;
        }
        return out;
    }
    if (o.field.find('.') != std::string::npos) throw Refused{"the name of a new field has no dot in it"};
    if (pages.empty()) throw Refused{"it has no page"};
    if (o.page < 0 || static_cast<size_t>(o.page) >= pages.size()) throw Refused{"there is no page " + std::to_string(o.page + 1)};
    out.page = o.page;
    out.box = o.box;
    out.name = o.field;
    for (int n = 1; out.name.empty() || names.count(out.name); ++n) out.name = "Signature" + std::to_string(n);
    return out;
}

/// What a signature looks like: a picture, and beside it who signed and when.
int lookOf(Document& doc, const Place& at, const SignOptions& o, const std::string& name, const std::string& date) {
    const float w = at.box.width(), h = at.box.height();
    std::string code = "q ";
    const gfx::Matrix toPage = doc.pages()[static_cast<size_t>(at.page)].toTopLeft().inverse();
    write::putMatrix(code, toPage);
    code += "cm 1 0 0 -1 ";
    write::putNums(code, {at.box.left, at.box.bottom});
    code += "cm\n";
    Dict fonts, images;
    float left = 0;
    std::string text = o.text;
    if (text.empty() && (o.pixels.empty() || w > h * 1.8f)) {
        text = name + "\n" + date;
        if (!o.reason.empty()) text += "\n" + o.reason;
        if (!o.location.empty()) text += "\n" + o.location;
    }
    if (!o.pixels.empty()) {
        const float room = text.empty() ? w : w * 0.45f, wide = static_cast<float>(o.pixelsWide), high = static_cast<float>(o.pixelsHigh);
        const float scale = std::min(room / wide, h / high);
        images.add("Im0", refOf(addPicture(doc, o.pixels.data(), o.pixelsWide, o.pixelsHigh)));
        code += "q ";
        write::putNums(code, {wide * scale, 0, 0, high * scale, (room - wide * scale) / 2, (h - high * scale) / 2});
        code += "cm /Im0 Do Q\n";
        left = room;
    }
    if (!text.empty()) {
        Typesetter type(doc);
        Typesetter::Look look;
        look.size = 1;
        const gfx::Point e = type.extent(text, look);
        Typesetter::Area area;
        area.width = w - left;
        area.height = h;
        area.wrap = true;
        look.size = std::clamp(std::min(e.x > 0 ? (area.width - 6) / e.x : 12.0f, e.y > 0 ? (h - 5) / e.y : 12.0f), 1.0f, 12.0f);
        code += "q 1 0 0 1 " + write::num(left) + " 0 cm\n" + type.draw(text, look, area, fonts) + "Q\n";
        type.finish();
    }
    code += "Q\n";
    const gfx::Rect r = toPage.map(at.box);
    const Object resources = dictOf({{"Font", fonts.empty() ? Object() : Object::ofDict(fonts)}, {"XObject", images.empty() ? Object() : Object::ofDict(images)}});
    return doc.add(streamOf(with(Dict(), {{"Type", nameOf("XObject")}, {"Subtype", nameOf("Form")}, {"BBox", numbersOf({r.left, r.top, r.right, r.bottom})}, {"Resources", resources}}), code));
}

/// What a certifying signature that is there allows, or 0.
int certified(Document& doc) {
    const Object v = doc.at(doc.at(doc.catalog(), "Perms"), "DocMDP");
    for (const Object& r : doc.list(v.dict()["Reference"]))
        if (doc.at(r, "TransformMethod").isName("DocMDP")) return std::clamp(doc.at(doc.at(r, "TransformParams"), "P").integer(2), 1, 3);
    return 0;
}

/// Puts the changes back when it is done, however that is.
struct Restored {
    Document& doc;
    const Document::State state;
    ~Restored() { doc.rewind(state); }
};

} // namespace

std::string sign(Document& doc, const SignOptions& o) {
    const Identity id = identityOf(o);
    bool before = false;
    for (const read::Field& f : read::fields(doc)) before = before || f.signedAlready;
    if (certified(doc) == 1) throw Refused{"it was certified by a signature that allows nothing after it"};
    if (o.certify && before) throw Refused{"only the first signature can certify"};
    if (doc.repaired() || o.scrub || (!before && !doc.crypt() && !doc.changes().empty())) {
        if (doc.crypt()) throw Refused{"an encrypted document that something was taken out of is saved first, and that signed"};
        SaveOptions anew;
        anew.scrub = o.scrub;
        const std::string bytes = save(doc, anew);
        std::string why;
        bool locked = false;
        const std::unique_ptr<Document> clean = Document::open(std::make_shared<const read::Bytes>(bytes.begin(), bytes.end()), "", why, locked);
        if (!clean || clean->repaired()) throw Refused{"it cannot be written: " + (why.empty() ? std::string("it is damaged") : why)};
        SignOptions rest = o;
        rest.scrub = false;
        const std::string out = sign(*clean, rest);
        OPENSSL_cleanse(rest.password.data(), rest.password.size());
        return out;
    }

    const Restored restored{doc, doc.state()};
    const Place at = placeOf(doc, o);
    const std::string name = o.name.empty() ? commonName(id.certificate.get()) : o.name;
    const Object when = now(), none;
    std::string date = read::isoDate(when.text());
    std::replace(date.begin(), date.end(), 'T', ' ');
    if (!date.empty() && date.back() == 'Z') date.replace(date.size() - 1, 1, " UTC");

    const size_t room = 16384 + sizeOf(id);
    Object reference;
    if (o.certify)
        reference = arrayOf({dictOf({{"Type", nameOf("SigRef")}, {"TransformMethod", nameOf("DocMDP")},
                                     {"TransformParams", dictOf({{"Type", nameOf("TransformParams")}, {"P", intOf(std::clamp(o.certify, 1, 3))}, {"V", nameOf("1.2")}})}})});
    const auto said = [&](const std::string& s) { return s.empty() ? none : textOf(s); };
    const int value = doc.add(dictOf({{"Type", nameOf("Sig")}, {"Filter", nameOf("Adobe.PPKLite")}, {"SubFilter", nameOf("adbe.pkcs7.detached")},
                                      {"ByteRange", arrayOf({intOf(0), intOf(9999999999), intOf(9999999999), intOf(9999999999)})},
                                      {"Contents", bytesOf(std::string(room, '\0'))}, {"M", when}, {"Name", said(name)}, {"Reason", said(o.reason)},
                                      {"Location", said(o.location)}, {"ContactInfo", said(o.contact)}, {"Reference", reference}}));

    const bool seen = at.box.width() >= 1 && at.box.height() >= 1;
    const Object look = seen ? dictOf({{"N", refOf(lookOf(doc, at, o, name, date))}}) : none;
    if (at.num) {
        doc.put(at.num, withKeys(doc.load({at.num, 0}), {{"V", refOf(value)}, {"AP", look}}));
    } else {
        const Page page = doc.pages()[static_cast<size_t>(at.page)];
        const gfx::Rect r = seen ? page.toTopLeft().inverse().map(at.box).sorted() : gfx::Rect{};
        const int field = doc.add(dictOf({{"Type", nameOf("Annot")}, {"Subtype", nameOf("Widget")}, {"FT", nameOf("Sig")}, {"T", textOf(at.name)}, {"V", refOf(value)},
                                          {"Rect", numbersOf({r.left, r.top, r.right, r.bottom})}, {"P", refOf(page.ref.num)}, {"F", intOf(132)}, {"AP", look}}));
        std::vector<Object> annots = doc.at(page.dict, "Annots").items();
        annots.push_back(refOf(field));
        setPage(doc, page, {{"Annots", arrayOf(std::move(annots))}});
        const Object form = formOf(doc);
        std::vector<Object> fields = doc.at(form, "Fields").items();
        fields.push_back(refOf(field));
        setForm(doc, withKeys(form, {{"Fields", arrayOf(std::move(fields))}}));
    }
    setForm(doc, withKeys(formOf(doc), {{"SigFlags", intOf(3)}, {"NeedAppearances", none}}));
    if (o.certify) setCatalog(doc, {{"Perms", withKeys(doc.at(doc.catalog(), "Perms"), {{"DocMDP", refOf(value)}})}});

    SaveOptions behind;
    behind.incremental = true;
    size_t start = 0;
    behind.watch = value;
    behind.watched = &start;
    std::string out = save(doc, behind);
    const size_t places = out.find(kPlaces, start), contents = out.find("/Contents <", start);
    if (!start || places == std::string::npos || contents == std::string::npos || places > contents) throw Refused{"it cannot be written"};
    const size_t first = contents + 10, second = first + 2 * room + 2;
    std::string range = "0 " + std::to_string(first) + ' ' + std::to_string(second) + ' ' + std::to_string(out.size() - second);
    range.resize(std::strlen(kPlaces), ' ');
    out.replace(places, range.size(), range);
    std::string data = out.substr(0, first);
    data.append(out, second, std::string::npos);
    const std::string made = signatureOver(data, id);
    if (made.size() > room) throw Refused{"the signature is larger than the room left for it"};
    const std::string hex = write::hexString(made);   // with its brackets
    out.replace(first + 1, hex.size() - 2, hex, 1, hex.size() - 2);
    return out;
}

// ---- A certificate of one's own --------------------------------------------

std::string createIdentity(const IdentityOptions& o) {
    if (o.name.empty()) throw Refused{"a name is needed"};
    if (o.password.empty()) throw Refused{"a password is needed: whoever has the file can sign with it"};
    ERR_clear_error();
    const Key key(EVP_RSA_gen(2048));
    const Certificate made(X509_new());
    const Big serial(BN_new());
    X509* const c = made.get();
    const auto need = [](bool good) { if (!good) throw Refused{"the certificate cannot be made: " + reason("there are no random numbers")}; };
    need(key && c && serial && BN_rand(serial.get(), 127, BN_RAND_TOP_ONE, BN_RAND_BOTTOM_ANY) == 1 && BN_to_ASN1_INTEGER(serial.get(), X509_get_serialNumber(c)));
    need(X509_set_version(c, 2) == 1 && X509_gmtime_adj(X509_getm_notBefore(c), -300) && X509_time_adj_ex(X509_getm_notAfter(c), std::clamp(o.days, 1, 36500), 0, nullptr) &&
         X509_set_pubkey(c, key.get()) == 1);
    const std::unique_ptr<X509_NAME, Freed<X509_NAME_free>> name(X509_NAME_new());
    need(name != nullptr);
    for (const auto& [field, value] : {std::pair{NID_commonName, &o.name}, std::pair{NID_organizationName, &o.organization}, std::pair{NID_pkcs9_emailAddress, &o.email}}) {
        if (value->empty()) continue;
        const int how = field == NID_pkcs9_emailAddress ? V_ASN1_IA5STRING : MBSTRING_UTF8;
        if (X509_NAME_add_entry_by_NID(name.get(), field, how, reinterpret_cast<const unsigned char*>(value->data()), static_cast<int>(std::min<size_t>(value->size(), 1000)), -1, 0) != 1)
            throw Refused{"the certificate cannot be made: " + reason("a name is too long")};
    }
    need(X509_set_subject_name(c, name.get()) == 1 && X509_set_issuer_name(c, name.get()) == 1);
    X509V3_CTX context;
    X509V3_set_ctx_nodb(&context);
    X509V3_set_ctx(&context, c, c, nullptr, nullptr, 0);
    for (const auto& [what, value] : {std::pair{NID_basic_constraints, "critical,CA:FALSE"}, std::pair{NID_key_usage, "critical,digitalSignature,nonRepudiation"},
                                      std::pair{NID_subject_key_identifier, "hash"}}) {
        const Extension e(X509V3_EXT_conf_nid(nullptr, &context, what, value));
        need(e && X509_add_ext(c, e.get(), -1) == 1);
    }
    need(X509_sign(c, key.get(), EVP_sha256()) > 0);
    const Pkcs12 file(PKCS12_create(o.password.c_str(), o.name.c_str(), key.get(), c, nullptr, 0, 0, 0, 0, 0));
    need(file != nullptr);
    unsigned char* der = nullptr;
    const int n = i2d_PKCS12(file.get(), &der);
    need(n > 0);
    const std::string out(reinterpret_cast<char*>(der), static_cast<size_t>(n));
    OPENSSL_clear_free(der, static_cast<size_t>(n));
    return out;
}

} // namespace bro::pdf::edit
