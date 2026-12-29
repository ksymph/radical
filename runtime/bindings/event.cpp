// UnityEngine.Event (IMGUIModule): the native event the managed Event wraps, and the event queue
// uGUI's InputField pops. Unity's player fills that queue from the OS message pump; Radical feeds
// it from the legacy Input state, so InputField (and other IMGUI consumers) see this frame's key
// presses and Input.inputString characters without a separate window-message queue.
#include <cstdint>
#include <deque>
#include <string>

#include "input/input.h"
#include "scripting/icalls.h"
#include "scripting/managed.h"

using namespace radical;

namespace {

// UnityEngine.EventType: KeyDown 4, KeyUp 5.
constexpr int32_t kKeyDown = 4;
constexpr int32_t kKeyUp = 5;
// UnityEngine.EventModifiers.
constexpr int32_t kShift = 1, kControl = 2, kAlt = 4, kCommand = 8;
// KeyCode: the last keyboard key before Mouse0 (323).
constexpr int kLastKeyboardKey = 319;

struct NativeEvent {
    int32_t display_index = 0;
    int32_t raw_type = 0;
    int32_t type = 0;
    int32_t key_code = 0;
    uint16_t character = 0;
    int32_t modifiers = 0;
    int32_t button = 0;
    int32_t click_count = 0;
    float pressure = 0;
    std::string command;
};

std::deque<NativeEvent> g_queue;
int g_queue_frame = -1;

int32_t current_modifiers() {
    int32_t m = 0;
    if (input::get_key(304) || input::get_key(303)) m |= kShift;   // LeftShift, RightShift
    if (input::get_key(306) || input::get_key(305)) m |= kControl; // LeftControl, RightControl
    if (input::get_key(308) || input::get_key(307)) m |= kAlt;     // LeftAlt, RightAlt
    if (input::get_key(310) || input::get_key(309)) m |= kCommand; // LeftCommand/Apple, RightCommand/Apple
    return m;
}

void push(int32_t type, int32_t key_code, uint16_t character) {
    NativeEvent e;
    e.raw_type = e.type = type;
    e.key_code = key_code;
    e.character = character;
    e.modifiers = current_modifiers();
    g_queue.push_back(std::move(e));
}

void build_queue() {
    const int frame = input::frame_number();
    if (frame == g_queue_frame) return;
    g_queue_frame = frame;
    g_queue.clear();
    // Characters first: a frame that types and then confirms (Return) must append before finishing.
    for (Il2CppChar c : input::input_string()) push(kKeyDown, 0, uint16_t(c));
    for (int code = 1; code <= kLastKeyboardKey; code++)
        if (input::get_key_down(code)) push(kKeyDown, code, 0);
    for (int code = 1; code <= kLastKeyboardKey; code++)
        if (input::get_key_up(code)) push(kKeyUp, code, 0);
}

NativeEvent* event_ptr(Il2CppObject* self) {
    if (!self) return nullptr;
    Il2CppClass* klass = il2cpp::il2cpp_object_get_class(self);
    FieldInfo* field = klass ? il2cpp::il2cpp_class_get_field_from_name(klass, "m_Ptr") : nullptr;
    if (!field) return nullptr;
    intptr_t ptr = 0;
    il2cpp::il2cpp_field_get_value(self, field, &ptr);
    return reinterpret_cast<NativeEvent*>(ptr);
}

void set_event_ptr(Il2CppObject* self, NativeEvent* event) {
    if (!self) return;
    Il2CppClass* klass = il2cpp::il2cpp_object_get_class(self);
    FieldInfo* field = klass ? il2cpp::il2cpp_class_get_field_from_name(klass, "m_Ptr") : nullptr;
    if (!field) return;
    intptr_t ptr = reinterpret_cast<intptr_t>(event);
    il2cpp::il2cpp_field_set_value(self, field, &ptr);
}

NativeEvent& ensure_event(Il2CppObject* self) {
    static NativeEvent fallback;
    NativeEvent* event = event_ptr(self);
    if (!event) {
        event = new NativeEvent();
        set_event_ptr(self, event);
    }
    return event ? *event : fallback;
}

}  // namespace

RADICAL_ICALL("UnityEngine.Event::Internal_Create(System.Int32)", intptr_t, event_internal_create,
              (int32_t display_index)) {
    auto* event = new NativeEvent();
    event->display_index = display_index;
    return reinterpret_cast<intptr_t>(event);
}

RADICAL_ICALL("UnityEngine.Event::Internal_Destroy(System.IntPtr)", void, event_internal_destroy, (intptr_t ptr)) {
    delete reinterpret_cast<NativeEvent*>(ptr);
}

RADICAL_ICALL("UnityEngine.Event::Internal_Copy(System.IntPtr)", intptr_t, event_internal_copy, (intptr_t other)) {
    const auto* src = reinterpret_cast<const NativeEvent*>(other);
    return reinterpret_cast<intptr_t>(src ? new NativeEvent(*src) : new NativeEvent());
}

RADICAL_ICALL("UnityEngine.Event::CopyFromPtr(System.IntPtr)", void, event_copy_from_ptr,
              (Il2CppObject* self, intptr_t ptr)) {
    const auto* src = reinterpret_cast<const NativeEvent*>(ptr);
    if (src) ensure_event(self) = *src;
}

RADICAL_ICALL("UnityEngine.Event::PopEvent(UnityEngine.Event)", bool, event_pop_event, (Il2CppObject* out_event)) {
    build_queue();
    if (g_queue.empty() || !out_event) return false;
    ensure_event(out_event) = std::move(g_queue.front());
    g_queue.pop_front();
    return true;
}

RADICAL_ICALL("UnityEngine.Event::GetEventCount()", int32_t, event_get_count, ()) {
    build_queue();
    return int32_t(g_queue.size());
}

RADICAL_ICALL("UnityEngine.Event::Internal_SetNativeEvent(System.IntPtr)", void, event_set_native_event,
              (intptr_t /*ptr*/)) {}

RADICAL_ICALL("UnityEngine.Event::Internal_Use()", void, event_internal_use, (Il2CppObject* /*self*/)) {}

RADICAL_ICALL("UnityEngine.Event::GetTypeForControl(System.Int32)", int32_t, event_get_type_for_control,
              (Il2CppObject* self, int32_t /*control_id*/)) {
    NativeEvent* event = event_ptr(self);
    return event ? event->type : 0;
}

RADICAL_ICALL("UnityEngine.Event::get_rawType()", int32_t, event_get_raw_type, (Il2CppObject* self)) {
    NativeEvent* event = event_ptr(self);
    return event ? event->raw_type : 0;
}

RADICAL_ICALL("UnityEngine.Event::get_type()", int32_t, event_get_type, (Il2CppObject* self)) {
    NativeEvent* event = event_ptr(self);
    return event ? event->type : 0;
}

RADICAL_ICALL("UnityEngine.Event::set_type(UnityEngine.EventType)", void, event_set_type,
              (Il2CppObject* self, int32_t type)) {
    ensure_event(self).type = type;
}

RADICAL_ICALL("UnityEngine.Event::get_button()", int32_t, event_get_button, (Il2CppObject* self)) {
    NativeEvent* event = event_ptr(self);
    return event ? event->button : 0;
}

RADICAL_ICALL("UnityEngine.Event::set_button(System.Int32)", void, event_set_button,
              (Il2CppObject* self, int32_t button)) {
    ensure_event(self).button = button;
}

RADICAL_ICALL("UnityEngine.Event::get_modifiers()", int32_t, event_get_modifiers, (Il2CppObject* self)) {
    NativeEvent* event = event_ptr(self);
    return event ? event->modifiers : 0;
}

RADICAL_ICALL("UnityEngine.Event::set_modifiers(UnityEngine.EventModifiers)", void, event_set_modifiers,
              (Il2CppObject* self, int32_t modifiers)) {
    ensure_event(self).modifiers = modifiers;
}

RADICAL_ICALL("UnityEngine.Event::get_pressure()", float, event_get_pressure, (Il2CppObject* self)) {
    NativeEvent* event = event_ptr(self);
    return event ? event->pressure : 0.0f;
}

RADICAL_ICALL("UnityEngine.Event::set_pressure(System.Single)", void, event_set_pressure,
              (Il2CppObject* self, float pressure)) {
    ensure_event(self).pressure = pressure;
}

RADICAL_ICALL("UnityEngine.Event::get_clickCount()", int32_t, event_get_click_count, (Il2CppObject* self)) {
    NativeEvent* event = event_ptr(self);
    return event ? event->click_count : 0;
}

RADICAL_ICALL("UnityEngine.Event::set_clickCount(System.Int32)", void, event_set_click_count,
              (Il2CppObject* self, int32_t click_count)) {
    ensure_event(self).click_count = click_count;
}

RADICAL_ICALL("UnityEngine.Event::get_character()", Il2CppChar, event_get_character, (Il2CppObject* self)) {
    NativeEvent* event = event_ptr(self);
    return event ? event->character : 0;
}

RADICAL_ICALL("UnityEngine.Event::set_character(System.Char)", void, event_set_character,
              (Il2CppObject* self, Il2CppChar character)) {
    ensure_event(self).character = character;
}

RADICAL_ICALL("UnityEngine.Event::get_keyCode()", int32_t, event_get_key_code, (Il2CppObject* self)) {
    NativeEvent* event = event_ptr(self);
    return event ? event->key_code : 0;
}

RADICAL_ICALL("UnityEngine.Event::set_keyCode(UnityEngine.KeyCode)", void, event_set_key_code,
              (Il2CppObject* self, int32_t key_code)) {
    ensure_event(self).key_code = key_code;
}

RADICAL_ICALL("UnityEngine.Event::get_displayIndex()", int32_t, event_get_display_index, (Il2CppObject* self)) {
    NativeEvent* event = event_ptr(self);
    return event ? event->display_index : 0;
}

RADICAL_ICALL("UnityEngine.Event::set_displayIndex(System.Int32)", void, event_set_display_index,
              (Il2CppObject* self, int32_t display_index)) {
    ensure_event(self).display_index = display_index;
}

RADICAL_ICALL("UnityEngine.Event::get_commandName()", Il2CppString*, event_get_command_name, (Il2CppObject* self)) {
    NativeEvent* event = event_ptr(self);
    return il2cpp::il2cpp_string_new(event ? event->command.c_str() : "");
}

RADICAL_ICALL("UnityEngine.Event::set_commandName(System.String)", void, event_set_command_name,
              (Il2CppObject* self, Il2CppString* name)) {
    ensure_event(self).command = name ? managed::to_utf8(name) : std::string();
}
