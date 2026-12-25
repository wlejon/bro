#include "pdf/edit/signatures.h"

#include "pdf/read/info.h"

#include <openssl/asn1.h>
#include <openssl/bio.h>
#include <openssl/bn.h>
#include <openssl/cms.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/objects.h>
#include <openssl/ts.h>
#include <openssl/x509.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <memory>
#include <span>
#include <unordered_set>

namespace bro::pdf::edit {

namespace {

template <auto Free> struct Freed {
    template <class T> void operator()(T* p) const { Free(p); }
};
using Bio = std::unique_ptr<BIO, Freed<BIO_free_all>>;
using Cms = std::unique_ptr<CMS_ContentInfo, Freed<CMS_ContentInfo_free>>;
using Stamp = std::unique_ptr<TS_TST_INFO, Freed<TS_TST_INFO_free>>;
using Certificate = std::unique_ptr<X509, Freed<X509_free>>;
using Octets = std::unique_ptr<ASN1_OCTET_STRING, Freed<ASN1_OCTET_STRING_free>>;
using Hash = std::unique_ptr<EVP_MD_CTX, Freed<EVP_MD_CTX_free>>;

Bio reading(const std::string& s) { return Bio(BIO_new_mem_buf(s.data(), static_cast<int>(s.size()))); }

std::string written(BIO* b) {
    char* data = nullptr;
    const long n = BIO_get_mem_data(b, &data);
    return n > 0 && data ? std::string(data, static_cast<size_t>(n)) : std::string();
}

std::string digest(const EVP_MD* how, const std::string& in) {
    unsigned char out[EVP_MAX_MD_SIZE];
    unsigned int n = 0;
    if (!how || !EVP_Digest(in.data(), in.size(), out, &n, how, nullptr)) return "";
    return std::string(reinterpret_cast<char*>(out), n);
}

std::string isoTime(const ASN1_TIME* t) {
    std::tm at{};
    if (!t || !ASN1_TIME_to_tm(t, &at)) return "";
    char text[64];
    std::snprintf(text, sizeof text, "%04d-%02d-%02dT%02d:%02d:%02dZ", at.tm_year + 1900, at.tm_mon + 1, at.tm_mday, at.tm_hour, at.tm_min, at.tm_sec);
    return text;
}

std::string nameOfParty(const X509_NAME* name) {
    if (!name) return "";
    if (const int at = X509_NAME_get_index_by_NID(name, NID_commonName, -1); at >= 0) {
        unsigned char* text = nullptr;
        const int n = ASN1_STRING_to_UTF8(&text, X509_NAME_ENTRY_get_data(X509_NAME_get_entry(name, at)));
        if (n > 0) {
            std::string out(reinterpret_cast<char*>(text), static_cast<size_t>(n));
            OPENSSL_free(text);
            return out;
        }
    }
    const Bio b(BIO_new(BIO_s_mem()));
    if (!b) return "";
    X509_NAME_print_ex(b.get(), name, 0, XN_FLAG_RFC2253 & ~static_cast<unsigned long>(ASN1_STRFLGS_ESC_MSB));
    return written(b.get());
}

void describe(const X509* cert, Signature& s) {
    if (!cert) return;
    s.signer = nameOfParty(X509_get_subject_name(cert));
    s.issuer = nameOfParty(X509_get_issuer_name(cert));
    s.validFrom = isoTime(X509_get0_notBefore(cert));
    s.validTo = isoTime(X509_get0_notAfter(cert));
    if (BIGNUM* n = ASN1_INTEGER_to_BN(X509_get0_serialNumber(cert), nullptr)) {
        if (char* hex = BN_bn2hex(n)) {
            s.serial = hex;
            OPENSSL_free(hex);
        }
        BN_free(n);
    }
}

std::string lastError(const char* other) {
    const char* why = ERR_reason_error_string(ERR_peek_last_error());
    return why ? why : other;
}

/// The bytes between the two ranges: a string in hex, and nothing else.
bool contentsIn(std::span<const uint8_t> file,size_t from, size_t to, std::string& out) {
    while (from < to && read::isSpace(file[from])) ++from;
    while (to > from && read::isSpace(file[to - 1])) --to;
    if (to - from < 2 || file[from] != '<' || file[to - 1] != '>') return false;
    int high = -1;
    for (size_t i = from + 1; i + 1 < to; ++i) {
        const int c = file[i];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (v < 0) {
            if (read::isSpace(c)) continue;
            return false;
        }
        if (high < 0) high = v;
        else {
            out.push_back(static_cast<char>(high << 4 | v));
            high = -1;
        }
    }
    return true;
}

/// A signature by the key itself, its certificate beside it (adbe.x509.rsa_sha1).
void verifyBare(Document& doc, const Object& v, const std::string& contents, const std::string& data, Signature& s) {
    Object given = doc.at(v, "Cert");
    if (given.isArray() && !given.items().empty()) given = doc.resolve(given.items()[0]);
    const unsigned char* p = reinterpret_cast<const unsigned char*>(given.text().data());
    const Certificate cert(d2i_X509(nullptr, &p, static_cast<long>(given.text().size())));
    p = reinterpret_cast<const unsigned char*>(contents.data());
    const Octets octets(d2i_ASN1_OCTET_STRING(nullptr, &p, static_cast<long>(contents.size())));
    if (!cert || !octets) {
        s.problem = "the signature or its certificate cannot be read";
        return;
    }
    describe(cert.get(), s);
    s.digest = "SHA1";
    const Hash hash(EVP_MD_CTX_new());
    EVP_PKEY* key = X509_get0_pubkey(cert.get());
    s.intact = hash && key && EVP_DigestVerifyInit(hash.get(), nullptr, EVP_sha1(), nullptr, key) == 1 &&
               EVP_DigestVerify(hash.get(), ASN1_STRING_get0_data(octets.get()), static_cast<size_t>(ASN1_STRING_length(octets.get())),
                                reinterpret_cast<const unsigned char*>(data.data()), data.size()) == 1;
    if (!s.intact) s.problem = "the document was changed after it was signed";
}

X509* signerOf(CMS_ContentInfo* cms) {
    CMS_set1_signers_certs(cms, nullptr, 0);
    STACK_OF(CMS_SignerInfo)* const infos = CMS_get0_SignerInfos(cms);
    X509* cert = nullptr;
    if (infos && sk_CMS_SignerInfo_num(infos) > 0) CMS_SignerInfo_get0_algs(sk_CMS_SignerInfo_value(infos, 0), nullptr, &cert, nullptr, nullptr);
    return cert;
}

/// Whether what a time stamp says (`info`, in DER) is about `data`; and when it was made.
bool stampIsOver(const std::string& info, const std::string& data, std::string& when) {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(info.data());
    const Stamp stamp(d2i_TS_TST_INFO(nullptr, &p, static_cast<long>(info.size())));
    if (!stamp) return false;
    TS_MSG_IMPRINT* const print = TS_TST_INFO_get_msg_imprint(stamp.get());
    const ASN1_OBJECT* object = nullptr;
    X509_ALGOR_get0(&object, nullptr, nullptr, TS_MSG_IMPRINT_get_algo(print));
    const ASN1_OCTET_STRING* const message = TS_MSG_IMPRINT_get_msg(print);
    const std::string stamped(reinterpret_cast<const char*>(ASN1_STRING_get0_data(message)), static_cast<size_t>(ASN1_STRING_length(message)));
    when = isoTime(TS_TST_INFO_get_time(stamp.get()));
    return !stamped.empty() && stamped == digest(EVP_get_digestbyobj(object), data);
}

/// The time stamp a signature carries, which is over the signature itself.
void readStamp(CMS_SignerInfo* signer, Signature& s) {
    const int at = CMS_unsigned_get_attr_by_NID(signer, NID_id_smime_aa_timeStampToken, -1);
    const ASN1_TYPE* const token = at >= 0 ? X509_ATTRIBUTE_get0_type(CMS_unsigned_get_attr(signer, at), 0) : nullptr;
    if (!token || token->type != V_ASN1_SEQUENCE) return;
    const unsigned char* p = ASN1_STRING_get0_data(token->value.sequence);
    const Cms cms(d2i_CMS_ContentInfo(nullptr, &p, ASN1_STRING_length(token->value.sequence)));
    const Bio inside(BIO_new(BIO_s_mem()));
    if (!cms || !inside || OBJ_obj2nid(CMS_get0_type(cms.get())) != NID_pkcs7_signed) return;
    const bool good = CMS_verify(cms.get(), nullptr, nullptr, nullptr, inside.get(), CMS_NO_SIGNER_CERT_VERIFY | CMS_BINARY) == 1;
    std::string said = written(inside.get());
    if (said.empty())
        if (ASN1_OCTET_STRING** const content = CMS_get0_content(cms.get()); content && *content)
            said.assign(reinterpret_cast<const char*>(ASN1_STRING_get0_data(*content)), static_cast<size_t>(ASN1_STRING_length(*content)));
    const ASN1_OCTET_STRING* const over = CMS_SignerInfo_get0_signature(signer);
    const std::string signature(reinterpret_cast<const char*>(ASN1_STRING_get0_data(over)), static_cast<size_t>(ASN1_STRING_length(over)));
    s.stampIntact = stampIsOver(said, signature, s.stampedAt) && good;
    if (const X509* const cert = signerOf(cms.get())) s.stampedBy = nameOfParty(X509_get_subject_name(cert));
}

void verify(Document& doc, const Object& v, const std::string& contents, const std::string& data, Signature& s) {
    const std::string how = doc.at(v, "SubFilter").text();
    if (how == "adbe.x509.rsa_sha1") return verifyBare(doc, v, contents, data, s);
    const unsigned char* p = reinterpret_cast<const unsigned char*>(contents.data());
    const Cms cms(d2i_CMS_ContentInfo(nullptr, &p, static_cast<long>(contents.size())));
    if (!cms || OBJ_obj2nid(CMS_get0_type(cms.get())) != NID_pkcs7_signed) {
        s.problem = "the signature cannot be read: " + lastError("it is of a kind that is not known");
        return;
    }
    const bool stamp = how == "ETSI.RFC3161", hashed = how == "adbe.pkcs7.sha1";
    const Bio over = stamp || hashed ? Bio() : reading(data);
    const Bio inside(BIO_new(BIO_s_mem()));
    const bool good = inside && CMS_verify(cms.get(), nullptr, nullptr, over.get(), inside.get(), CMS_NO_SIGNER_CERT_VERIFY | CMS_BINARY) == 1;
    if (!good) s.problem = lastError("it is not right");

    CMS_set1_signers_certs(cms.get(), nullptr, 0);
    STACK_OF(CMS_SignerInfo)* const infos = CMS_get0_SignerInfos(cms.get());
    if (infos && sk_CMS_SignerInfo_num(infos) > 0) {
        CMS_SignerInfo* const info = sk_CMS_SignerInfo_value(infos, 0);
        X509* cert = nullptr;
        X509_ALGOR* algorithm = nullptr;
        CMS_SignerInfo_get0_algs(info, nullptr, &cert, &algorithm, nullptr);
        describe(cert, s);
        if (algorithm) {
            const ASN1_OBJECT* object = nullptr;
            X509_ALGOR_get0(&object, nullptr, nullptr, algorithm);
            if (const char* name = OBJ_nid2sn(OBJ_obj2nid(object))) s.digest = name;
        }
        if (const int at = CMS_signed_get_attr_by_NID(info, NID_pkcs9_signingTime, -1); at >= 0) {
            const ASN1_TYPE* t = X509_ATTRIBUTE_get0_type(CMS_signed_get_attr(info, at), 0);
            if (t && (t->type == V_ASN1_UTCTIME || t->type == V_ASN1_GENERALIZEDTIME)) s.signedAt = isoTime(t->value.asn1_string);
        }
        readStamp(info, s);
    }
    if (!good) return;
    s.intact = true;
    if (!stamp && !hashed) return;
    // It is over a digest: that has to be the document's.
    const std::string said = written(inside.get());
    s.intact = hashed ? said == digest(EVP_sha1(), data) : stampIsOver(said, data, s.signedAt);
    if (!s.intact) s.problem = "the document was changed after it was signed";
}

Signature readOne(Document& doc, const std::string& field, const Object& v) {
    Signature s;
    s.field = field;
    const auto text = [&](const char* key) { return read::textString(doc.at(v, key).text()); };
    s.name = text("Name");
    s.reason = text("Reason");
    s.location = text("Location");
    s.contact = text("ContactInfo");
    s.date = read::isoDate(text("M"));
    s.kind = doc.at(v, "SubFilter").isName("ETSI.RFC3161") || doc.at(v, "Type").isName("DocTimeStamp") ? "timestamp" : "approval";
    for (const Object& r : doc.list(v.dict()["Reference"])) {
        if (!doc.at(r, "TransformMethod").isName("DocMDP")) continue;
        s.kind = "certification";
        s.allows = std::clamp(doc.at(doc.at(r, "TransformParams"), "P").integer(2), 1, 3);
    }

    const auto& file = doc.file();
    const std::vector<double> range = doc.numbers(v.dict()["ByteRange"]);
    const double size = static_cast<double>(file.size());
    if (range.size() != 4 || range[0] != 0 || range[1] < 0 || range[2] < range[1] || range[3] < 0 || range[2] + range[3] > size) {
        s.problem = "it does not say which bytes of the file it is over";
        return s;
    }
    const size_t first = static_cast<size_t>(range[1]), second = static_cast<size_t>(range[2]), end = second + static_cast<size_t>(range[3]);
    s.covered = static_cast<int64_t>(end);
    s.wholeFile = std::all_of(file.begin() + static_cast<std::ptrdiff_t>(end), file.end(), [](uint8_t c) { return read::isSpace(c); });
    std::string contents;
    if (!contentsIn(file, first, second, contents)) {
        s.problem = "it leaves out more of the file than itself";
        return s;
    }
    doc.budget.take(end);
    if (doc.budget.spent() || end > size_t{1} << 30) {
        s.problem = "the file is too large to be checked";
        return s;
    }
    std::string data(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(first));
    data.append(file.begin() + static_cast<std::ptrdiff_t>(second), file.begin() + static_cast<std::ptrdiff_t>(end));
    ERR_clear_error();
    verify(doc, v, contents, data, s);
    ERR_clear_error();
    return s;
}

void walk(Document& doc, const Object& raw, const std::string& prefix, bool above, std::unordered_set<int>& seen, std::vector<Signature>& out, int depth) {
    if (depth > 32 || out.size() >= 1000 || doc.budget.spent() || (raw.isRef() && !seen.insert(raw.ref().num).second)) return;
    const Object node = doc.resolve(raw);
    std::string name = prefix;
    if (node.dict().has("T")) name += (prefix.empty() ? "" : ".") + read::textString(doc.at(node, "T").text());
    const bool sign = node.dict().has("FT") ? doc.at(node, "FT").isName("Sig") : above;
    if (const Object v = doc.at(node, "V"); sign && v.isDict()) out.push_back(readOne(doc, name, v));
    const Object kids = doc.at(node, "Kids");
    for (const Object& k : kids.items()) walk(doc, k, name, sign, seen, out, depth + 1);
}

} // namespace

std::vector<Signature> signatures(Document& doc) {
    std::vector<Signature> out;
    std::unordered_set<int> seen;
    const Object fields = doc.at(formOf(doc), "Fields");
    for (const Object& f : fields.items()) walk(doc, f, "", false, seen, out, 0);
    return out;
}

} // namespace bro::pdf::edit
