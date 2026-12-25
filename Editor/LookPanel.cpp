// T26.2: the changes of a Look Zone in the Inspector: a value of the Environment, what is done with it, and how much.
#include "EditorApp.h"
#include <Acheron/World/LookZones.h>
#include <algorithm>
#include <format>

namespace acheron::editor
{
    using namespace world;
    using reflect::FieldType;

    bool EditorApp::drawLookChanges(std::vector<std::string>& lines)
    {
        static const std::vector<std::string> names = [] {
            std::vector<std::string> n;
            for (const LookField& f : lookFields()) n.push_back(f.info->label);
            return n;
        }();
        static const std::vector<std::string> hows{ "Set to", "Add", "Times" }, only{ "Set to" };
        const std::vector<LookField>& fields = lookFields();
        const auto isSwitch = [](const LookField& f) { return f.info->type == FieldType::Bool || f.info->type == FieldType::Enum; };
        const auto isVector = [](const LookField& f) { return f.info->type == FieldType::Vec3 || f.info->type == FieldType::Color; };
        // What does nothing yet: the value of a new Environment, or times 1.
        const auto fresh = [&](const LookField& f) {
            LookChange c{ &f, isSwitch(f) ? LookChange::How::Set : LookChange::How::Times, { 1, 1, 1 } };
            if (isSwitch(f))
            {
                const EnvironmentComponent env{};
                c.value = { f.info->type == FieldType::Bool ? (f.info->ref<bool>(&env) ? 1.0f : 0.0f) : static_cast<f32>(f.info->ref<i32>(&env)), 0, 0 };
            }
            return c;
        };
        bool changed = false;
        usize gone = lines.size();
        m_ui.heading("Changes");
        for (usize i = 0; i < lines.size(); ++i)
        {
            m_ui.pushId(static_cast<u64>(i));
            std::string error;
            std::optional<LookChange> c = readLookChange(lines[i], error);
            if (!c)
            {
                changed |= m_ui.inputText("##line", lines[i], true);
                m_ui.textDim(error);
            }
            else
            {
                i32 which = static_cast<i32>(c->field - fields.data()), how = static_cast<i32>(c->how);
                bool edited = false;
                if (m_ui.combo("Value##which", which, names)) { c = fresh(fields[static_cast<usize>(which)]); how = static_cast<i32>(c->how); edited = true; }
                const reflect::FieldInfo& f = *c->field->info;
                if (m_ui.combo("Change##how", how, isSwitch(*c->field) ? only : hows))
                {
                    c->how = static_cast<LookChange::How>(how);
                    c->value = c->how == LookChange::How::Add ? Vec3{} : Vec3{ 1, 1, 1 };
                    edited = true;
                }
                const bool set = c->how == LookChange::How::Set;
                if (f.type == FieldType::Bool) { bool on = c->value.x > 0.5f; if (m_ui.checkbox("On##value", on)) { c->value.x = on ? 1.0f : 0.0f; edited = true; } }
                else if (f.type == FieldType::Enum) { i32 at = static_cast<i32>(c->value.x); if (m_ui.combo("Amount##value", at, f.enumNames)) { c->value.x = static_cast<f32>(at); edited = true; } }
                else if (f.type == FieldType::Color && set) edited |= m_ui.colorEdit("Amount##value", c->value);
                else if (isVector(*c->field)) edited |= m_ui.dragFloat3("Amount##value", c->value, 0.01f);
                else edited |= m_ui.dragFloat("Amount##value", c->value.x, set ? f.speed : 0.01f, set ? f.min : 0.0f, set ? f.max : 0.0f, "{:.4f}");
                if (!f.tooltip.empty()) m_ui.tooltip(f.tooltip);
                if (edited) { lines[i] = writeLookChange(*c); changed = true; }
            }
            if (m_ui.button("Remove")) gone = i;
            m_ui.separator();
            m_ui.popId();
        }
        if (gone < lines.size()) { lines.erase(lines.begin() + static_cast<std::ptrdiff_t>(gone)); changed = true; }
        if (m_ui.button("Add Change")) { lines.push_back("exposure + 0"); changed = true; }
        m_ui.tooltip("One more value of the Environment that is different here.");
        return changed;
    }
}
