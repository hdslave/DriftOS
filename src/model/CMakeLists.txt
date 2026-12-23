# model/: the document (plan §4.1). Includes base only.
app_module(model SOURCES Model.cpp EnvTime.cpp Mode2000Envelope.cpp PluginMotion.cpp DEPS app::base)
