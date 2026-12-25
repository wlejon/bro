#pragma once
#include "dom/string_flat_map.h"
#include <string>

namespace bro::dom {

class Element;

class StyleProxy {
public:
    explicit StyleProxy(Element* owner = nullptr);

    std::string getProperty(const std::string& name) const;
    void setProperty(const std::string& name, const std::string& value);
    void removeProperty(const std::string& name);

    const std::string& cssText() const;
    void setCssText(const std::string& text);

    // The `style` attribute: the text it was given for as long as no
    // declaration has been changed since, then the declarations' own.
    const std::string& attributeText() const { return asGiven_ ? given_ : cssText(); }
    void setAttributeText(const std::string& text);

    bool empty() const { return properties_.empty(); }
    size_t size() const { return properties_.size(); }
    const StringFlatMap& properties() const { return properties_; }

    // A value is kept with its priority behind it ("red !important"). Takes
    // that off; whether there was one.
    static bool splitImportant(std::string& value);

    static std::string camelToKebab(const std::string& camel);
    static std::string kebabToCamel(const std::string& kebab);

private:
    void put(const std::string& name, const std::string& value);
    bool erase(const std::string& name);
    void noteIfForcedInherit(const std::string& name);
    void parse(const std::string& text);
    void invalidateCssText() {
        cssTextDirty_ = true;
        asGiven_ = false;
    }

    StringFlatMap properties_;
    Element* owner_;
    std::string given_;
    bool asGiven_ = false;
    mutable std::string cssTextCache_;
    mutable bool cssTextDirty_ = true;
};

} // namespace bro::dom
