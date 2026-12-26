// src/f4staging/f4blk_140bc0000_2_f2.cpp: Fallout 4 staging unit (functions of one address window and flag set, until the unit map moves them
// into their original files: standards Q8).
#include "f4_common.h"


// @f4 0x140bc2040
namespace f4m_140bc2040 {
struct MovieObjectInterface;
struct PipboySettings;

struct MovieValue {
    MovieObjectInterface* objectInterface;
    enum ValueType {
        Undefined = 0,
        Boolean = 2,
        UInt = 4,
        Number = 5,
        DisplayObject = 10,
        ManagedBit = 0x40,
        TypeMask = 0x8f
    };
    ValueType type;
    union {
        bool boolean;
        uint32_t integer;
        double number;
        void* object;
    } data;
    void* movie;

    bool IsDisplayObject() const { return (type & TypeMask) == DisplayObject; }
    bool IsManaged() const { return (type & ManagedBit) != 0; }
    void Release();
};

void FUN_1420b9c80(MovieObjectInterface*, MovieValue* reference, void* object);
bool FUN_1420d05e0(MovieObjectInterface*, void* object, const char* name, MovieValue*, bool isDisplayObject);
bool FUN_1420a5b50(MovieObjectInterface*, void* array, uint32_t index, MovieValue*);

inline void MovieValue::Release()
{
    if (IsManaged())
        FUN_1420b9c80(objectInterface, this, data.object);
}

struct OptionList {
    MovieValue option;
    MovieValue property;

    void Get(const MovieValue* args, uint32_t index, uint32_t id)
    {
        FUN_1420a5b50(args->objectInterface, args->data.object, index, &option);
        Set("ID", id);
    }

    void Set(const char* name, uint32_t number)
    {
        property.objectInterface = nullptr;
        property.type = MovieValue::UInt;
        property.data.integer = number;
        SetProperty(name);
    }

    void Set(const char* name, double number)
    {
        property.objectInterface = nullptr;
        property.type = MovieValue::Number;
        property.data.number = number;
        SetProperty(name);
    }

    void Set(const char* name, bool enabled)
    {
        property.objectInterface = nullptr;
        property.type = MovieValue::Boolean;
        property.data.boolean = enabled;
        SetProperty(name);
    }

    void SetProperty(const char* name)
    {
        FUN_1420d05e0(option.objectInterface, option.data.object, name, &property, option.IsDisplayObject());
        property.Release();
    }

};

extern float DAT_1436d4d50, DAT_1437826d0, DAT_1437826e8;
extern float DAT_1436d4d68, DAT_1437826a0, DAT_1437826b8;
extern float DAT_1436d4d80, DAT_143782640, DAT_143782658;
extern float DAT_1436d8b68, DAT_1436d8b08, DAT_1436d8b20;
extern bool DAT_143782760, DAT_143796150, DAT_1437825b0;
extern float DAT_143782628;
extern int32_t DAT_143806738, DAT_143806750, DAT_143806768;
extern float DAT_1438ca440, DAT_1438ca458, DAT_1438ca470;
extern PipboySettings* DAT_1458d0ae0;

bool FUN_1412b3470(PipboySettings*);
bool FUN_1412b3460(PipboySettings*);
uint32_t FUN_140a09d20();
uint32_t FUN_140a09d10();

inline float Normalize(float current, float min, float max)
{
    float result = (current - min) / (max - min);
    const float upperBound = 1.0f;
    if (result > 0.0f) {
        if (!(result < upperBound))
            return upperBound;
    } else {
        result = 0.0f;
    }
    return result;
}

// F4RHI: our own options as extra rows of this list (F4RHI_OPTIONS_INGAME=1 in f4rhi.dll; docs/port/CHANGES.md 3.13;
// dev notes options_menu.md section 5), so that the renderer's settings are in the game's own Settings > Display. The
// switch is on in the play configuration; no automated test covers the rows (none sends input).
// The menu's movie passes the Display array in, this function fills the 17 rows the movie made, and the movie then
// shows every element that has an ID, drawing it by its `movieType` (0 slider, 1 stepper with `options`, 2 checkbox).
// So rows appended here are drawn like the game's own. The DLL says what the rows are
// (F4RHI_OptionsMenuRow: 0 ends the list); no DLL, no such export or the switch off: nothing is appended.
// A change comes back through OnSettingsValueChange (0x140bc3910) by the row's ID.
extern "C" __declspec(dllimport) void* __stdcall GetModuleHandleA(const char*);
extern "C" __declspec(dllimport) void* __stdcall GetProcAddress(void*, const char*);
bool FUN_1420c2970(MovieObjectInterface*, void* array, const MovieValue* value);   // Scaleform::GFx::Value::ObjectInterface::PushBack
void FUN_1420ff480(void* movie, MovieValue* value, const char* className, const MovieValue* args, unsigned int argCount);   // Scaleform::GFx::Movie::CreateObject
void FUN_1420ff050(void* movie, MovieValue* value);   // Scaleform::GFx::Movie::CreateArray
struct F4RhiMenuRow { unsigned size; unsigned id; int movieType; int choiceCount; double value; const char* text; const char* choices[8]; };   // as in rhi\options\options_glue.inl
typedef int __cdecl F4RHI_OptionsMenuRow_t(int row, F4RhiMenuRow* out);

static void F4RHI_SetString(MovieValue& object, const char* name, const char* text)
{
    MovieValue v;
    v.objectInterface = nullptr;
    v.type = static_cast<MovieValue::ValueType>(6);   // VT_String: an unmanaged pointer, copied by the movie
    v.data.object = const_cast<char*>(text);
    FUN_1420d05e0(object.objectInterface, object.data.object, name, &v, object.IsDisplayObject());
}

static void F4RHI_AppendOptions(void* menu, const MovieValue* options)
{
    static F4RHI_OptionsMenuRow_t* s_pRow = 0;
    static bool s_bLooked = false;
    if (!s_bLooked)
    {
        if (void* hrhi = GetModuleHandleA("f4rhi.dll"))
            s_pRow = reinterpret_cast<F4RHI_OptionsMenuRow_t*>(GetProcAddress(hrhi, "F4RHI_OptionsMenuRow"));
        s_bLooked = true;
    }
    void* movie = menu ? *reinterpret_cast<void**>(static_cast<char*>(menu) + 0x40) : nullptr;   // IMenu::uiMovie
    if (!s_pRow || !movie || !options || !options->objectInterface)
        return;
    for (int i = 0; i < 64; ++i)
    {
        F4RhiMenuRow row;
        row.size = sizeof row;
        if (!s_pRow(i, &row))
            break;
        OptionList entry;
        entry.option.objectInterface = nullptr;
        entry.option.type = MovieValue::Undefined;
        FUN_1420ff480(movie, &entry.option, nullptr, nullptr, 0);
        if (!entry.option.objectInterface)
            break;
        F4RHI_SetString(entry.option, "text", row.text);
        entry.Set("movieType", static_cast<uint32_t>(row.movieType));
        entry.Set("ID", row.id);
        entry.Set("value", row.value);
        entry.Set("defaultVal", row.value);   // the menu's "reset to defaults" leaves our rows as they are
        if (row.movieType == 1)
        {
            MovieValue choices;
            choices.objectInterface = nullptr;
            choices.type = MovieValue::Undefined;
            FUN_1420ff050(movie, &choices);
            if (choices.objectInterface)
            {
                for (int c = 0; c < row.choiceCount && c < 8; ++c)
                {
                    MovieValue name;
                    name.objectInterface = nullptr;
                    name.type = static_cast<MovieValue::ValueType>(6);
                    name.data.object = const_cast<char*>(row.choices[c]);
                    FUN_1420c2970(choices.objectInterface, choices.data.object, &name);
                }
                FUN_1420d05e0(entry.option.objectInterface, entry.option.data.object, "options", &choices, false);
                choices.Release();
            }
        }
        FUN_1420c2970(options->objectInterface, options->data.object, &entry.option);
        entry.option.Release();
    }
}

void FUN_140bc2040(void* menu, const MovieValue* options)
{
    OptionList list;
    list.option.objectInterface = nullptr;
    list.option.type = MovieValue::Undefined;

    list.Get(options, 0, 10);
    list.Set("value", static_cast<double>(Normalize(DAT_1436d4d50, DAT_1437826d0, DAT_1437826e8)));
    list.Set("defaultVal", 0.3077);
    list.Get(options, 1, 11);
    list.Set("value", static_cast<double>(Normalize(DAT_1436d4d68, DAT_1437826a0, DAT_1437826b8)));
    list.Set("defaultVal", 0.2857);
    list.Get(options, 2, 12);
    list.Set("value", static_cast<double>(Normalize(DAT_1436d4d80, DAT_143782640, DAT_143782658)));
    list.Set("defaultVal", 0.3571);
    list.Get(options, 3, 13);
    list.Set("value", static_cast<double>(Normalize(DAT_1436d8b68, DAT_1436d8b08, DAT_1436d8b20)));
    list.Set("defaultVal", 0.53);

    list.Get(options, 4, 14);
    list.Set("value", static_cast<double>(DAT_143782760 ? 1.0 : 0.0));
    list.Set("defaultVal", 1.0);
    list.Get(options, 5, 15);
    list.Set("value", static_cast<double>(DAT_143796150 ? 1.0 : 0.0));
    list.Set("defaultVal", 1.0);
    list.Get(options, 6, 16);
    list.Set("value", static_cast<double>(FUN_1412b3470(DAT_1458d0ae0) ? 1.0 : 0.0));
    list.Set("defaultVal", 0.0);
    list.Get(options, 7, 17);
    list.Set("value", static_cast<double>(FUN_1412b3460(DAT_1458d0ae0) ? 1.0 : 0.0));
    list.Set("defaultVal", 0.0);
    list.Get(options, 8, 18);
    list.Set("value", static_cast<double>(DAT_1437825b0 ? 1.0 : 0.0));
    list.Set("defaultVal", 1.0);
    list.Get(options, 9, 19);
    list.Set("value", FUN_140a09d20());
    list.Set("defaultVal", FUN_140a09d10());
    list.Get(options, 10, 20);
    list.Set("value", static_cast<double>(DAT_143782628));
    list.Set("defaultVal", 1.0);

    const float channelScale = 1.0f / 255.0f;
    list.Get(options, 11, 21);
    list.Set("value", static_cast<double>(DAT_143806738 * channelScale));
    list.Set("defaultVal", static_cast<double>(18.0 / 255.0));
    list.Set("hudColorUpdate", true);
    list.Get(options, 12, 22);
    list.Set("value", static_cast<double>(DAT_143806750 * channelScale));
    list.Set("defaultVal", 1.0);
    list.Set("hudColorUpdate", true);
    list.Get(options, 13, 23);
    list.Set("value", static_cast<double>(DAT_143806768 * channelScale));
    list.Set("defaultVal", static_cast<double>(21.0 / 255.0));
    list.Set("hudColorUpdate", true);

    list.Get(options, 14, 24);
    list.Set("value", static_cast<double>(DAT_1438ca440));
    list.Set("defaultVal", static_cast<double>(0.08f));
    list.Set("pipboyColorUpdate", true);
    list.Get(options, 15, 25);
    list.Set("value", static_cast<double>(DAT_1438ca458));
    list.Set("defaultVal", 1.0);
    list.Set("pipboyColorUpdate", true);
    list.Get(options, 16, 26);
    list.Set("value", static_cast<double>(DAT_1438ca470));
    list.Set("defaultVal", static_cast<double>(0.09f));
    list.Set("pipboyColorUpdate", true);

    list.option.Release();
    F4RHI_AppendOptions(menu, options);   // F4RHI: our rows after the game's 17 (see above); nothing without f4rhi.dll
}
}   // namespace f4m_140bc2040
