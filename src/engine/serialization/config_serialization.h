//
// Created by William on 2026-06-13.
//

#ifndef WILL_ENGINE_CONFIG_SERIALIZATION_H
#define WILL_ENGINE_CONFIG_SERIALIZATION_H

namespace Render
{
struct AntiAliasingConfiguration;
struct CSMParams;
struct DDGIParams;
struct DonutTAAConfiguration;
struct GTAOConfiguration;
struct LocalShadowParams;
struct PostProcessConfiguration;
struct ReSTIRParams;
struct ReflectionConfiguration;
struct ReflectionProbeConfiguration;
struct SMAAConfiguration;
struct TAAConfiguration;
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
void Serialize(const Render::ReSTIRParams& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::ReSTIRParams& p);

void Serialize(const Render::DDGIParams& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::DDGIParams& p);

void Serialize(const Render::ReflectionConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::ReflectionConfiguration& p);

void Serialize(const Render::ReflectionProbeConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::ReflectionProbeConfiguration& p);

void Serialize(const Render::GTAOConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::GTAOConfiguration& p);

void Serialize(const Render::CSMParams& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::CSMParams& p);
void Serialize(const Render::LocalShadowParams& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::LocalShadowParams& p);

void Serialize(const Render::SMAAConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::SMAAConfiguration& p);

void Serialize(const Render::TAAConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::TAAConfiguration& p);

void Serialize(const Render::DonutTAAConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::DonutTAAConfiguration& p);

void Serialize(const Render::AntiAliasingConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::AntiAliasingConfiguration& p);

void Serialize(const Render::PostProcessConfiguration& p, Core::TextWriter& w);
void Deserialize(const Core::TextReader& r, Render::PostProcessConfiguration& p);
}

#endif //WILL_ENGINE_CONFIG_SERIALIZATION_H
