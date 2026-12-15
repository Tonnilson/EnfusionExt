#include <intercept/InterceptCommon.h>

/*
* EnfusionExtExample.c
class EnfusionExtExample
{
    static proto bool IsLoaded();
    static proto int Add(int a, int b);
    static proto string Hello();

    static void RunExample()
    {
        if (IsLoaded()) {
            Print(Add(2, 2));
            Print(Hello());
        }
    }
}
*/
class ExampleScriptClass final : public ScriptClassBaseSimple<"EnfusionExtExample">
{
public:
    static void Add(FunctionArgumentsHandler& args, FunctionResultHandler& result)
    {
        result.SetAs<int>(args.GetAs<int>(0) + args.GetAs<int>(1));
    }

    static void Hello(FunctionArgumentsHandler& args, FunctionResultHandler& result)
    {
        Intercept::Print(LogLevel::Normal, "EnfusionExtExample::Hello() - Hello from C++");
        result.SetAs<const char*>("Hello from C++");
    }

    void DoSetup(RegisterFuncHandler registerFunction, Intercept::ClassType*) override
    {
        registerFunction("Add", &Add);
        registerFunction("Hello", &Hello);
    }
};

// The constructor queues this class until Intercept::Init receives the host API.
ExampleScriptClass exampleScriptClass;

void __cdecl Initialize(const Version, const HostApi& host)
{
    if (!Intercept::Init(host))
        EngineLogText(host.FormatLogMessage, LogLevel::Warning, 9, "ScriptLoaderExample: ScriptLoader is unavailable or incompatible");
}

extern "C" {
    PLUGIN_EXPORT PluginInfo GPluginInfo = {
        .init = Initialize,
        .priority = 50,
    };
}
