// Header controls: preset browser (prev / menu / next / inline save) and A/B compare.
#pragma once
#include "../Presets.h"
#include "Theme.h"

namespace ui {

class ArrowButton : public juce::Button {
public:
    ArrowButton(bool right) : Button(right ? "next" : "prev"), r(right) {}
    void paintButton(juce::Graphics& g, bool over, bool down) override {
        auto b = getLocalBounds().toFloat().reduced(1);
        g.setColour(col::well);
        g.fillRoundedRectangle(b, 3.f);
        g.setColour(over ? col::dim : col::wellEdge);
        g.drawRoundedRectangle(b, 3.f, 1.f);
        auto c = b.getCentre();
        float s = 3.5f;
        juce::Path p;
        if (r)
            p.addTriangle(c.x - s * 0.6f, c.y - s, c.x - s * 0.6f, c.y + s, c.x + s * 0.8f, c.y);
        else
            p.addTriangle(c.x + s * 0.6f, c.y - s, c.x + s * 0.6f, c.y + s, c.x - s * 0.8f, c.y);
        g.setColour(down ? col::accent : (over ? col::text : col::dim));
        g.fillPath(p);
    }

private:
    bool r;
};

class PresetBar : public juce::Component, public juce::SettableTooltipClient, private juce::TextEditor::Listener {
public:
    std::function<void()> onChange;
    explicit PresetBar(PresetManager& pm) : presets(pm) {
        addAndMakeVisible(prev);
        addAndMakeVisible(next);
        addAndMakeVisible(save);
        prev.setTooltip("Previous preset");
        next.setTooltip("Next preset");
        prev.onClick = [this] {
            presets.step(-1);
            changed();
        };
        next.onClick = [this] {
            presets.step(1);
            changed();
        };
        save.setButtonText("SAVE");
        save.setTooltip("Save the current settings as a user preset. Presets never change the Input gain.");
        save.onClick = [this] {
            beginNaming();
        };
        addChildComponent(editor);
        editor.setFont(sans(13.f));
        editor.setJustification(juce::Justification::centred);
        editor.setIndents(4, 4);
        editor.addListener(this);
    }
    void refresh() {
        bool m = presets.isModified();
        int c = presets.current();
        if (m != lastMod || c != lastCur) {
            lastMod = m;
            lastCur = c;
            repaint();
        }
        setTooltip(c >= 0 && c < presets.size() ? presets.get(c).description : juce::String("Unsaved settings"));
    }
    void resized() override {
        auto r = getLocalBounds();
        save.setBounds(r.removeFromRight(52));
        r.removeFromRight(6);
        next.setBounds(r.removeFromRight(24));
        r.removeFromRight(4);
        prev.setBounds(r.removeFromLeft(24));
        r.removeFromLeft(4);
        nameArea = r;
        editor.setBounds(r);
    }
    void paint(juce::Graphics& g) override {
        auto r = nameArea.toFloat();
        drawWell(g, r, 4.f);
        if (editor.isVisible())
            return;
        auto t = r.reduced(10, 0);
        bool factory = presets.current() >= 0 && presets.current() < presets.numFactory();
        g.setFont(sans(8.5f, true).withExtraKerningFactor(0.1f));
        g.setColour(col::faint);
        g.drawText(presets.current() < 0 ? "" : (factory ? "FACTORY" : "USER"), t.removeFromLeft(52),
                   juce::Justification::centredLeft);
        juce::Path a;
        float ax = t.getRight() - 4, ay = t.getCentreY();
        a.addTriangle(ax - 3.5f, ay - 1.8f, ax + 3.5f, ay - 1.8f, ax, ay + 2.4f);
        g.setColour(col::dim);
        g.fillPath(a);
        t.removeFromRight(14);
        g.setFont(sans(13.5f));
        g.setColour(col::text);
        g.drawText(presets.currentName() + (lastMod ? " *" : ""), t, juce::Justification::centred, true);
    }
    void mouseDown(const juce::MouseEvent& e) override {
        if (!nameArea.contains(e.getPosition()))
            return;
        juce::PopupMenu m;
        m.addSectionHeader("Factory");
        for (int i = 0; i < presets.numFactory(); ++i)
            m.addItem(i + 1, presets.get(i).name, true, i == presets.current());
        m.addSectionHeader("User");
        if (presets.size() == presets.numFactory())
            m.addItem(-1, "(none saved yet)", false);
        for (int i = presets.numFactory(); i < presets.size(); ++i)
            m.addItem(i + 1, presets.get(i).name, true, i == presets.current());
        m.addSeparator();
        m.addItem(10001, "Save as...");
        bool isUser = presets.current() >= presets.numFactory() && presets.current() < presets.size();
        m.addItem(10002, "Delete \"" + presets.currentName() + "\"", isUser);
        m.addItem(10003, "Show preset folder");
        m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMinimumWidth(getWidth()),
                        [safe = juce::Component::SafePointer<PresetBar>(this)](int r) {
                            if (!safe || r == 0)
                                return;
                            auto& self = *safe;
                            if (r <= self.presets.size()) {
                                self.presets.load(r - 1);
                                self.changed();
                            } else if (r == 10001)
                                self.beginNaming();
                            else if (r == 10002) {
                                self.presets.deleteUser(self.presets.current());
                                self.changed();
                            } else if (r == 10003) {
                                auto d = PresetManager::userDir();
                                d.createDirectory();
                                d.revealToUser();
                            }
                        });
    }

private:
    void beginNaming() {
        editor.setText(presets.current() >= presets.numFactory() ? presets.currentName() : juce::String(), false);
        editor.setTextToShowWhenEmpty("Preset name, Enter to save", col::faint);
        editor.setVisible(true);
        editor.grabKeyboardFocus();
        editor.selectAll();
        repaint();
    }
    void endNaming(bool commit) {
        if (!editor.isVisible())
            return;
        if (commit && editor.getText().trim().isNotEmpty())
            presets.saveUser(editor.getText());
        editor.setVisible(false);
        changed();
    }
    void textEditorReturnKeyPressed(juce::TextEditor&) override { endNaming(true); }
    void textEditorEscapeKeyPressed(juce::TextEditor&) override { endNaming(false); }
    void textEditorFocusLost(juce::TextEditor&) override { endNaming(false); }
    void changed() {
        lastCur = -2;
        refresh();
        repaint();
        if (onChange)
            onChange();
    }

    PresetManager& presets;
    ArrowButton prev{false}, next{true};
    juce::TextButton save;
    juce::TextEditor editor;
    juce::Rectangle<int> nameArea;
    bool lastMod = false;
    int lastCur = -2;
};

class ABBar : public juce::Component {
public:
    explicit ABBar(ABCompare& c) : ab(c) {
        for (int i = 0; i < 2; ++i) {
            keys[i].setButtonText(i ? "B" : "A");
            keys[i].setTooltip(
                "Compare two complete settings (Input gain included). Click the other letter to switch.");
            keys[i].onClick = [this, i] {
                ab.select(i);
                refresh();
            };
            addAndMakeVisible(keys[i]);
        }
        copy.setTooltip("Copy the active settings to the other slot.");
        copy.onClick = [this] {
            ab.copyToOther();
            flash = 12;
        };
        addAndMakeVisible(copy);
        refresh();
    }
    void refresh() {
        for (int i = 0; i < 2; ++i)
            keys[i].setToggleState(ab.active() == i, juce::dontSendNotification);
        copy.setButtonText(juce::String(juce::CharPointer_UTF8(ab.active() ? "B \xe2\x86\x92 A" : "A \xe2\x86\x92 B")));
        if (flash > 0) {
            copy.setToggleState(--flash > 0, juce::dontSendNotification);
        }
    }
    void resized() override {
        auto r = getLocalBounds();
        copy.setBounds(r.removeFromRight(62));
        r.removeFromRight(8);
        keys[1].setBounds(r.removeFromRight(34));
        r.removeFromRight(3);
        keys[0].setBounds(r.removeFromRight(34));
    }

private:
    ABCompare& ab;
    juce::TextButton keys[2], copy;
    int flash = 0;
};

}  // namespace ui
