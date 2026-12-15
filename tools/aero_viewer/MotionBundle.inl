struct PublishedMotionBundle {
    std::filesystem::path root;
    std::string entry;
    struct Asset { std::filesystem::path full; std::string kind; std::vector<std::string> families; };
    std::map<std::string,Asset> assets;
};

bool ValidatePublishedMotionBundle(const std::filesystem::path& path,PublishedMotionBundle& bundle,std::string& error) {
    using realscript::tooling::Json;
    using namespace aero::motion;
    namespace fs=std::filesystem;
    std::error_code ec;
    const auto fail=[&](std::string why){error=std::move(why);return false;};
    bundle.root=fs::canonical(path,ec);
    if (ec || !fs::is_directory(bundle.root,ec)) return fail("bundle directory is missing or unreadable");
    const auto safeFile=[&](std::string uri,fs::path& full,std::string* normalized) {
        if (uri.empty() || uri.find_first_of(":\0",0,2)!=std::string::npos) return false;
        std::replace(uri.begin(),uri.end(),'\\','/');
        const auto rel=fs::u8path(uri);
        if (rel.is_absolute() || rel.has_root_path()) return false;
        for (const auto& c:rel) if (c==".." || c==".") return false;
        std::error_code status;
        full=fs::canonical(bundle.root/rel,status);
        if (status || !fs::is_regular_file(full,status)) return false;
        const auto into=full.lexically_relative(bundle.root);
        if (into.empty() || into.is_absolute() || *into.begin()=="..") return false;
        if (normalized) *normalized=rel.generic_u8string();
        return true;
    };
    fs::path manifest;
    if (!safeFile("motion-bundle.json",manifest,nullptr)) return fail("missing or escaping motion-bundle.json");
    const auto manifestBytes=fs::file_size(manifest,ec);
    if (ec || manifestBytes>1024u*1024u) return fail("motion-bundle.json exceeds the size limit");
    std::ifstream input(manifest,std::ios::binary);
    std::string text((std::istreambuf_iterator<char>(input)),{});
    if (text.compare(0u,3u,"\xef\xbb\xbf")==0) text.erase(0u,3u);
    auto parsed=Json::parse(text,error);
    if (!parsed || !parsed->isObject()) return fail("invalid motion-bundle.json: "+error);
    const auto field=[&](const char* key){return parsed->find(key);};
    const auto format=field("format"),version=field("version"),amob=field("amobVersion"),entry=field("entry"),assets=field("assets");
    if (!format || format->stringValue()!="aerostudio-motion-bundle" || !version ||
        !version->isNumber() || version->numberValue()!=1.0) return fail("unsupported motion bundle format/version (runtime supports schema 1)");
    if (!amob || !amob->isNumber() || amob->numberValue()!=kAmobVersion) return fail("incompatible AMOB version in manifest (runtime expects "+std::to_string(kAmobVersion)+")");
    fs::path asset;
    if (!entry || !safeFile(entry->stringValue(),asset,&bundle.entry) || asset.extension()!=".amob")
        return fail("missing or unsafe AMOB entry: "+(entry?entry->stringValue():std::string{}));
    constexpr std::uintmax_t maxAmob=64u*1024u*1024u;
    constexpr std::uintmax_t maxBundle=256u*1024u*1024u;
    const auto amobBytes=fs::file_size(asset,ec);
    if (ec || amobBytes<64u || amobBytes>maxAmob) return fail("AMOB entry violates the 64 MiB size limit or is truncated");
    std::uintmax_t total=manifestBytes+amobBytes;
    if (!assets || !assets->isArray() || assets->arrayValue().size()>4096u) return fail("invalid assets array");
    for (const auto& row:assets->arrayValue()) {
        const auto name=row.find("path"),kind=row.find("kind"),bytes=row.find("bytes"),families=row.find("families");
        if (!name || !kind || !bytes || !bytes->isNumber() || bytes->numberValue()<0 || !std::isfinite(bytes->numberValue()))
            return fail("invalid asset record");
        PublishedMotionBundle::Asset data;
        std::string normalized;
        if (!safeFile(name->stringValue(),data.full,&normalized))
            return fail("missing or unsafe asset path: "+name->stringValue());
        const auto size=fs::file_size(data.full,ec);
        if (ec || static_cast<double>(size)!=bytes->numberValue()) return fail("asset byte count mismatch: "+normalized);
        if (size>maxBundle-total) return fail("bundle declared files exceed 256 MiB");
        total+=size;
        data.kind=kind->stringValue();
        if (data.kind!="image" && data.kind!="font" && data.kind!="shader" && data.kind!="sidecar" && data.kind!="sprite-import" && data.kind!="license")
            return fail("unsupported asset kind for "+normalized+": "+data.kind);
        if (families) {
            if (!families->isArray() || data.kind!="font") return fail("invalid font families: "+normalized);
            for (const auto& family:families->arrayValue()) {
                if (!family.isString() || family.stringValue().empty()) return fail("invalid font alias: "+normalized);
                data.families.push_back(family.stringValue());
            }
        }
        if (!bundle.assets.emplace(normalized,std::move(data)).second) return fail("duplicate asset path: "+normalized);
    }
    MotionDocumentOwner decoded;
    std::string decodeError;
    if (!DecodeAmobFromFile(asset,decoded,&decodeError)) return fail("AMOB incompatible or corrupt ("+bundle.entry+"): "+decodeError);
    const auto& doc=decoded.View();
    if (doc.artboards.empty()) return fail("AMOB has no artboard to mount");
    const auto required=[&](std::string_view raw,std::string_view kind) {
        if (raw.empty()) return true;
        fs::path full; std::string key;
        if (!safeFile(std::string(raw),full,&key)) return fail("missing or unsafe AMOB dependency: "+std::string(raw));
        const auto it=bundle.assets.find(key);
        if (it==bundle.assets.end() || it->second.kind!=kind)
            return fail("undeclared or wrong-kind AMOB dependency: "+key);
        return true;
    };
    for (const auto& mesh:doc.meshes) if (!required(doc.ResolveString(mesh.imageAssetUri),"image")) return false;
    for (const auto& sprite:doc.spriteFrames) {
        const auto texture=doc.ResolveString(sprite.textureUri);
        if (!required(texture,"image")) return false;
        if (!doc.ResolveString(sprite.sliceName).empty() &&
            !required(std::string(texture)+".import","sprite-import")) return false;
    }
    for (const auto& paint:doc.paints) if (!required(doc.ResolveString(paint.customShaderUri),"shader")) return false;
    for (const auto& row:doc.texts) {
        const auto family=doc.ResolveString(row.fontFamily);
        if (family.empty() || doc.ResolveString(row.text).empty()) continue;
        const auto listed=std::any_of(bundle.assets.begin(),bundle.assets.end(),[&](const auto& item){
            return item.second.kind=="font" &&
                std::any_of(item.second.families.begin(),item.second.families.end(),
                    [&](const std::string& alias){return std::string_view(alias)==family;});
        });
        if (!listed) return fail("missing published font family alias: "+std::string(family));
    }
    return true;
}

std::string MotionBundleXml(std::string_view src) {
    std::string out;
    for (const char c:src) {
        if(c=='&') out+="&amp;";
        else if(c=='<') out+="&lt;";
        else if(c=='"') out+="&quot;";
        else out+=c;
    }
    return out;
}
