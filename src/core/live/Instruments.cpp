#include "core/live/Instruments.h"

#include <algorithm>
#include <array>
#include <string_view>
#include <vector>

#include <juce_core/juce_core.h>

#include "core/live/Language.h"
#include "core/util/Files.h"

namespace maxdaw::live {

namespace {

struct Names {
  Family family;
  // Beginnings of words. With a '.' at the end it is all of the word, or its plural.
  std::vector<std::string_view> begin;
};

const std::array<Names, 10>& allNames() {
  static const std::array<Names, 10> names = {{
      {Family::Voices, {"lead voc", "voz.", "vozes.", "voice", "vocal", "vocais.", "coro.", "coral.", "choir", "chorus.", "soprano", "contralto", "tenor", "barito", "cantor", "vox."}},
      {Family::Woodwinds,
       {"tenor sax", "soprano sax", "baritone sax", "bass clarinet", "bass flute", "corno ingles", "english horn", "cor angl", "gaita", "flaut", "flute", "picc", "picolo", "oboe", "clarinet", "clarone", "fagot", "bassoon", "contrafagot", "contrabassoon", "corne.", "sax", "recorder", "pifano", "ney.", "duduk", "shakuhachi", "ocarin",
        "madeiras.", "woodwind", "sopro.", "whistle"}},
      {Family::Brass, {"tenor tromb", "bass tromb", "tromp", "trumpet", "tromb", "tuba", "corno.", "horn", "corneta", "cornet.", "fluge", "bombardino", "eufonio", "euphon", "metais.", "brass", "fanfar"}},
      {Family::Strings, {"violin", "viola.", "violonc", "violon.", "cello", "celli.", "celo.", "double bass", "basses.", "contrabaix", "contrabass", "corda.", "string", "spicc", "pizz", "arco.", "rabeca", "fiddle", "erhu", "kemence"}},
      {Family::Plucked,
       {"viola caipira", "lead guitar", "violao", "violoes", "guitar", "harpa", "harp.", "alaude", "oud.", "lute", "banjo", "bandol", "mandol", "cavaq", "ukulele", "sitar", "koto.", "qanun", "kanun", "charango", "lira.",
        "lyre.", "bouzouki", "dulcimer", "kora."}},
      {Family::Keys, {"piano", "rhodes", "wurl", "cravo", "harpsi", "orgao", "orgaos", "organ", "celesta", "acordeao", "acordeo", "accordion", "teclas.", "sanfona", "clavinet", "teclado", "keys.", "keyboard", "harmonium", "melotron", "mellotron"}},
      {Family::Synths, {"synth", "sintet", "sint.", "pad.", "lead.", "arp.", "arpej", "arpeg", "seq.", "sequen", "saw.", "supersaw", "textura", "texture", "drone", "atmos", "pluck", "moog"}},
      {Family::Bass, {"baixo", "bass.", "sub.", "subgrave", "808."}},
      {Family::Percussion,
       {"bass drum", "bateria", "drum", "perc", "bumbo", "kick", "caixa.", "snare", "hat.", "hihat", "chimbal", "chimbau", "prato", "cymbal", "crash", "ride.", "zabumba", "cuica", "cajon", "atabaque", "tom.", "toms.", "timp", "taiko", "darbu", "pandeir", "conga", "bongo", "shaker", "ganza",
        "clap", "palma", "tambo", "daf.", "riq.", "marimba", "vibraf", "vibraph", "xilof", "xylo", "glock", "sino", "bell.", "gong", "triang", "crotal", "djembe", "surdo", "agogo", "ritmo", "levada", "beat.",
        "groove", "castanh", "castan", "cowbell", "frame."}},
      {Family::Effects, {"fx.", "sfx.", "efeito", "effect", "riser", "impact", "whoosh", "sweep", "ruido", "noise", "boom", "transic", "transit", "ambien"}},
  }};
  return names;
}

juce::String plain(const std::string& name) {
  // Accented letters of Portuguese, Spanish and French.
  static const juce::String accented = juce::String::fromUTF8("áàâãäéèêëíìîïóòôõöúùûüçñ");
  static const juce::String letters("aaaaaeeeeiiiiooooouuuucn");
  // JUCE leaves accented capitals as they are.
  return juce::String::fromUTF8(files::lowerCase(name).c_str()).replaceCharacters(accented, letters);
}

// How many characters of the rest of a name fit; 0: it is something else.
int fits(const juce::String& rest, std::string_view begin) {
  const bool whole = begin.back() == '.';
  if (whole) begin.remove_suffix(1);
  const auto length = static_cast<int>(begin.size());
  if (!rest.startsWith(juce::String(begin.data(), begin.size()))) return 0;
  if (!whole) return length;
  const int after = length + (rest[length] == 's' ? 1 : 0);
  return juce::CharacterFunctions::isLetter(rest[after]) ? 0 : length;
}

}  // namespace

Family familyOf(const std::string& name) {
  const juce::String text = plain(name);
  for (int at = 0; at < text.length(); ++at) {
    if (at > 0 && juce::CharacterFunctions::isLetterOrDigit(text[at - 1])) continue;
    const juce::String rest = text.substring(at);
    Family found = Family::Other;
    int most = 0;
    for (const Names& names : allNames())
      for (const std::string_view begin : names.begin)
        if (const int length = fits(rest, begin); length > most) {
          most = length;
          found = names.family;
        }
    if (most > 0) return found;
  }
  return Family::Other;
}

std::string familyName(Family family) {
  switch (family) {
    case Family::Voices: return say("Voices", "Vozes");
    case Family::Woodwinds: return say("Woodwinds", "Madeiras");
    case Family::Brass: return say("Brass", "Metais");
    case Family::Strings: return say("Strings", "Cordas");
    case Family::Plucked: return say("Guitars and harps", "Dedilhadas");
    case Family::Keys: return say("Keys", "Teclas");
    case Family::Synths: return say("Synths", "Sintetizadores");
    case Family::Bass: return say("Bass", "Baixo");
    case Family::Percussion: return say("Percussion", "Percussão");
    case Family::Effects: return say("Effects", "Efeitos");
    case Family::Other: break;
  }
  return say("Others", "Outros");
}

}  // namespace maxdaw::live
