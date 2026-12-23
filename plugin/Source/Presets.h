// Factory + user presets and A/B compare. Message thread only (hosts call program changes there).
// Presets deliberately leave Input, Output, Gain Match and Dither alone: a preset changes how the limiter
// behaves, not how hard it is driven or how loud it plays, so browsing presets never jumps the level.
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>

#include <map>

class PresetManager {
public:
    struct Preset {
        juce::String name, description;
        std::map<juce::String, float> values;  // parameter id -> plain value
        bool factory = true;
        juce::File file;
    };

    // ids a preset stores (everything except Input, Output, Gain Match, Dither and the dev detector/TP switches)
    static const juce::StringArray& presetIds() {
        static const juce::StringArray ids{"ceiling", "character", "link", "dev_smoother", "dev_release", "dev_window"};
        return ids;
    }

    explicit PresetManager(juce::AudioProcessorValueTreeState& s) : st(s) {
        auto f = [&](const char* n, const char* d, float ceil, float ch, int link, int sm, int rel, int win) {
            Preset p;
            p.name = n;
            p.description = d;
            p.values = {{"ceiling", ceil},           {"character", ch},           {"link", (float)link},
                        {"dev_smoother", (float)sm}, {"dev_release", (float)rel}, {"dev_window", (float)win}};
            factory.push_back(p);
        };
        //   name                 description                                              ceil  char link sm rel win
        f("Default", "Balanced starting point: tracked sub window, correlation link.", -0.6f, 50, 0, 0, 0, 0);
        f("Transparent", "Longer hold and dual release: least audible on dense masters.", -0.6f, 70, 0, 0, 1, 0);
        f("Punchy", "Short hold, fast recovery: keeps transient snap, more LF movement.", -0.6f, 20, 0, 0, 0, 0);
        f("Sub-Safe", "Longest bass hold with a quick release: clean subs, detail kept.", -0.6f, 100, 0, 0, 0, 0);
        f("Streaming -1 dBTP", "Default behaviour with the ceiling at -1.0 dBTP.", -1.0f, 50, 0, 0, 0, 0);
        f("Wide Image", "Independent L/R gain: most transparent on wide material.", -0.6f, 50, 1, 0, 0, 0);
        f("Locked Image", "Fully linked gain: the stereo image never moves.", -0.6f, 50, 2, 0, 0, 0);
        f("Vintage Smooth", "Smoothstep envelope, fixed hold: a softer, rounder movement.", -0.6f, 60, 0, 2, 0, 2);
        rescanUser();
    }

    // ------------------------------------------------------------------- browsing
    int size() const { return (int)factory.size() + (int)user.size(); }
    const Preset& get(int i) const {
        return i < (int)factory.size() ? factory[(size_t)i] : user[(size_t)(i - (int)factory.size())];
    }
    int numFactory() const { return (int)factory.size(); }
    int current() const { return cur; }
    juce::String currentName() const { return cur >= 0 && cur < size() ? get(cur).name : juce::String("Custom"); }

    void load(int i) {
        if (i < 0 || i >= size())
            return;
        for (auto& [id, v] : get(i).values)
            if (auto* p = st.getParameter(id)) {
                p->beginChangeGesture();
                p->setValueNotifyingHost(p->convertTo0to1(v));
                p->endChangeGesture();
            }
        cur = i;
    }
    void step(int d) {
        int n = size();
        if (n)
            load(((cur < 0 ? 0 : cur + d) % n + n) % n);
    }

    // true if the current parameter values differ from the loaded preset
    bool isModified() const {
        if (cur < 0 || cur >= size())
            return true;
        for (auto& [id, v] : get(cur).values)
            if (auto* p = st.getParameter(id))
                if (std::abs(p->convertFrom0to1(p->getValue()) - v) > 1e-3f)
                    return true;
        return false;
    }

    // ------------------------------------------------------------------- user presets
    static juce::File userDir() {
        return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile("os.10")
            .getChildFile("os.limiter")
            .getChildFile("Presets");
    }
    void setUserDirForTests(const juce::File& d) {
        dirOverride = d;
        rescanUser();
    }

    bool saveUser(const juce::String& rawName) {
        auto name = juce::File::createLegalFileName(rawName.trim());
        if (name.isEmpty())
            return false;
        juce::XmlElement x("OsLimiterPreset");
        x.setAttribute("name", name);
        x.setAttribute("version", 1);
        for (auto& id : presetIds())
            if (auto* p = st.getParameter(id)) {
                auto* e = x.createNewChildElement("param");
                e->setAttribute("id", id);
                e->setAttribute("value", p->convertFrom0to1(p->getValue()));
            }
        auto dir = dirOverride != juce::File() ? dirOverride : userDir();
        dir.createDirectory();
        auto f = dir.getChildFile(name + ".oslpreset");
        if (!x.writeTo(f))
            return false;
        rescanUser();
        for (int i = 0; i < size(); ++i)
            if (!get(i).factory && get(i).file == f)
                cur = i;
        return true;
    }
    bool deleteUser(int i) {
        if (i < numFactory() || i >= size())
            return false;
        bool ok = get(i).file.deleteFile();
        rescanUser();
        cur = -1;
        return ok;
    }
    void rescanUser() {
        juce::String keep = cur >= numFactory() && cur < size() ? get(cur).name : juce::String();
        user.clear();
        auto dir = dirOverride != juce::File() ? dirOverride : userDir();
        for (auto& f : dir.findChildFiles(juce::File::findFiles, false, "*.oslpreset")) {
            auto x = juce::XmlDocument::parse(f);
            if (!x || !x->hasTagName("OsLimiterPreset"))
                continue;
            Preset p;
            p.factory = false;
            p.file = f;
            p.name = x->getStringAttribute("name", f.getFileNameWithoutExtension());
            p.description = "User preset";
            for (auto* e : x->getChildWithTagNameIterator("param"))
                if (presetIds().contains(e->getStringAttribute("id")))
                    p.values[e->getStringAttribute("id")] = (float)e->getDoubleAttribute("value");
            user.push_back(p);
        }
        std::sort(user.begin(), user.end(), [](auto& a, auto& b) { return a.name.compareNatural(b.name) < 0; });
        if (keep.isNotEmpty())
            for (int i = numFactory(); i < size(); ++i)
                if (get(i).name == keep)
                    cur = i;
    }

    // ------------------------------------------------------------------- state
    void setCurrentByName(const juce::String& n) {
        cur = -1;
        for (int i = 0; i < size(); ++i)
            if (get(i).name == n) {
                cur = i;
                break;
            }
    }

private:
    juce::AudioProcessorValueTreeState& st;
    std::vector<Preset> factory, user;
    int cur = 0;
    juce::File dirOverride;
};

// A/B compare: two complete parameter snapshots (input gain included, so a level change can be
// compared too). Switching stores the live state into the active slot and recalls the other.
class ABCompare {
public:
    explicit ABCompare(juce::AudioProcessorValueTreeState& s) : st(s) {}
    int active() const { return act; }
    void select(int slot) {
        slot &= 1;
        if (slot == act)
            return;
        slots[act] = st.copyState();
        if (!slots[slot].isValid())
            slots[slot] = slots[act].createCopy();  // first visit: start as a copy
        recall(slots[slot]);
        act = slot;
    }
    void toggle() { select(1 - act); }
    void copyToOther() { slots[1 - act] = st.copyState(); }  // "A -> B" when A is active

    // `live` is the current parameter state (it belongs to the active slot)
    juce::ValueTree toTree(const juce::ValueTree& live) const {
        juce::ValueTree t("AB");
        t.setProperty("active", act, nullptr);
        for (int i = 0; i < 2; ++i)
            if (auto src = i == act ? live : slots[i]; src.isValid()) {
                auto c = src.createCopy();
                c.setProperty("slot", i, nullptr);
                t.appendChild(c, nullptr);
            }
        return t;
    }
    void fromTree(const juce::ValueTree& t) {
        slots[0] = slots[1] = {};
        act = juce::jlimit(0, 1, (int)t.getProperty("active", 0));
        for (auto c : t)
            if (c.hasType(st.state.getType())) {
                auto copy = c.createCopy();
                copy.removeProperty("slot", nullptr);
                slots[(int)c.getProperty("slot", 0) & 1] = copy;
            }
    }

private:
    void recall(const juce::ValueTree& v) {
        // set each parameter through the host-notifying path so automation/UI follow
        for (auto* p : st.processor.getParameters())
            if (auto* rp = dynamic_cast<juce::RangedAudioParameter*>(p)) {
                if (rp->paramID == "dither")
                    continue;  // an export setting: the same for A and B
                auto child = v.getChildWithProperty("id", rp->paramID);
                // a slot saved before a parameter existed recalls that parameter's default
                const float def = rp->convertFrom0to1(rp->getDefaultValue());
                float plain = child.isValid() ? (float)child.getProperty("value", def) : def;
                rp->beginChangeGesture();
                rp->setValueNotifyingHost(rp->convertTo0to1(plain));
                rp->endChangeGesture();
            }
    }
    juce::AudioProcessorValueTreeState& st;
    juce::ValueTree slots[2];
    int act = 0;
};
