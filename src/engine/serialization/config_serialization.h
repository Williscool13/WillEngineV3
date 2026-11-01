//
// Created by William on 2026-06-13.
//

#ifndef WILL_ENGINE_CONFIG_SERIALIZATION_H
#define WILL_ENGINE_CONFIG_SERIALIZATION_H

namespace Core
{
struct ReSTIRParams;
struct DDGIParams;
struct ReflectionConfiguration;
struct ReflectionProbeConfiguration;
struct GTAOConfiguration;
struct CSMParams;
struct LocalShadowParams;
struct SMAAConfiguration;
struct TAAConfiguration;
struct DonutTAAConfiguration;
struct AntiAliasingConfiguration;
struct PostProcessConfiguration;
}

namespace Core
{
class TextWriter;
class TextReader;
}

namespace Engine::ConfigSerialization
{
/**
 * Per-config text (de)serialization shared by the project config and profile files. Deserialize reads field-by-field with the passed-in struct supplying defaults, so missing keys keep their current value; ReSTIRParams nests its atrous/svgf/relax/reblur blocks.
 */
void Serialize(const Core::ReSTIRParams& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::ReSTIRParams& p);

void Serialize(const Core::DDGIParams& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::DDGIParams& p);

void Serialize(const Core::ReflectionConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::ReflectionConfiguration& p);

void Serialize(const Core::ReflectionProbeConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::ReflectionProbeConfiguration& p);

void Serialize(const Core::GTAOConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::GTAOConfiguration& p);

void Serialize(const Core::CSMParams& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::CSMParams& p);
void Serialize(const Core::LocalShadowParams& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::LocalShadowParams& p);

void Serialize(const Core::SMAAConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::SMAAConfiguration& p);

void Serialize(const Core::TAAConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::TAAConfiguration& p);

void Serialize(const Core::DonutTAAConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::DonutTAAConfiguration& p);

void Serialize(const Core::AntiAliasingConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::AntiAliasingConfiguration& p);

void Serialize(const Core::PostProcessConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Core::PostProcessConfiguration& p);
}

#endif //WILL_ENGINE_CONFIG_SERIALIZATION_H
