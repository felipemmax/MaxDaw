#include "ui/live/LiveComponent.h"

#include <algorithm>
#include <system_error>
#include <utility>

#include "core/live/Language.h"
#include "core/live/Messages.h"
#include "core/session/ProjectFolder.h"
#include "core/util/DetachedProcess.h"
#include "core/util/Files.h"
#include "ui/Theme.h"
#include "ui/util/UiSettings.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kTimerHz = 15;
constexpr int kGap = 8;
constexpr int kTwoColumnsFrom = 860;
constexpr std::int64_t kStayWithSongMs = 60 * 1000;     // agents take turns between songs
constexpr std::int64_t kStayWithChosenMs = 30 * 60 * 1000;
constexpr std::int64_t kStayForAnswerMs = 10 * 60 * 1000;
constexpr std::int64_t kUnreadHintMs = 2 * 60 * 1000;
constexpr std::int64_t kJustRecordedMs = 5 * 60 * 1000;
constexpr std::int64_t kJustAskedMs = 60 * 1000;
constexpr std::int64_t kReadMs = 5 * 1000;
constexpr std::int64_t kSameTakeMs = 15 * 1000;  // between an export and the end of its copy
constexpr std::int64_t kOneClickMs = 1500;       // a second one comes by mistake
constexpr std::size_t kMenuMixes = 5;
constexpr std::size_t kMostSongs = 20;
constexpr int kQuoted = 60;  // characters of a message
constexpr int kLeastPicture = 42;
constexpr int kLeastFeed = 40;
constexpr int kNextFrom = 280;  // width for what is playing and the button behind it

juce::String speak(const char* english, const char* portuguese) { return toJuce(live::say(english, portuguese)); }

const juce::KeyPress& listenKey() {
  static const juce::KeyPress key(juce::KeyPress::spaceKey, juce::ModifierKeys::ctrlModifier, 0);
  return key;
}
const juce::KeyPress& recordingsKey() {
  static const juce::KeyPress key('m', juce::ModifierKeys::ctrlModifier, 0);
  return key;
}

juce::String quoted(const std::string& text) {
  const juce::String all = toJuce(text).replaceCharacters("\r\n", "  ");
  if (all.length() <= kQuoted) return "\"" + all + "\"";
  const juce::String cut = all.substring(0, kQuoted);
  const juce::String words = cut.upToLastOccurrenceOf(" ", false, false);
  return "\"" + (words.isEmpty() ? cut : words).trimEnd() + ellipsis() + "\"";
}

// A click leaves the keyboard where it is, the message box; Tab reaches them all.
void makeReachable(juce::Component& component) {
  component.setWantsKeyboardFocus(true);
  component.setMouseClickGrabsKeyboardFocus(false);
  component.setHasFocusOutline(true);
}

}  // namespace

bool LiveComponent::MessageField::keyPressed(const juce::KeyPress& key) {
  if (key == listenKey() || key == recordingsKey() || key == juce::KeyPress::escapeKey) return false;
  if (key.getKeyCode() == juce::KeyPress::returnKey) {
    if (key.getModifiers().isShiftDown())
      insertTextAtCaret("\n");
    else if (onSend)
      onSend();
    return true;
  }
  return juce::TextEditor::keyPressed(key);
}

LiveComponent::LiveComponent(Options options)
    : options_(std::move(options)), settings_(live::settings()), snapshot_(std::make_shared<LiveModel::Snapshot>()), heardUpTo_(live::nowMs()), player_(options_.sound), renderer_(options_.program) {
  setLookAndFeel(&look_);
  setOpaque(true);
  setWantsKeyboardFocus(true);

  title_.setFont(theme::font(17.0f, true));
  addAndMakeVisible(title_);
  songs_.onChoose = [this](const std::string& id) {
    picture_.clearSelection();
    choose({id});
  };
  addAndMakeVisible(songs_);
  open_.setButtonText(speak("Open in MaxDaw", "Abrir no MaxDaw"));
  open_.setTooltip(speak("Shows the project itself in the window of the MaxDaw the agent works in", "Mostra o próprio projeto, na janela do MaxDaw em que o agente trabalha"));
  open_.onClick = [this] { openProject(); };
  addChildComponent(open_);
  more_.setButtonText(speak("Options", "Opções"));
  more_.onClick = [this] { showOptions(); };
  addAndMakeVisible(more_);

  addAndMakeVisible(now_);
  pictureView_.setViewedComponent(&picture_, false);
  pictureView_.setScrollBarsShown(true, false);
  pictureView_.setScrollBarThickness(9);
  addAndMakeVisible(pictureView_);
  picture_.onPlay = [this](const std::string& take) { listenTo(take); };
  picture_.onSelection = [this] {
    showAbout();
    resized();
    if (about_.getText().isNotEmpty() && message_.isShowing()) message_.grabKeyboardFocus();  // what to say about it
  };
  parts_.onChoose = [this](const std::string& take) { listenTo(take); };
  addAndMakeVisible(parts_);
  feed_.onPlay = [this](const std::string& take) { listenTo(take); };
  addAndMakeVisible(feed_);
  addChildComponent(notice_);

  about_.setFont(theme::font(12.0f));
  about_.setColour(juce::Label::textColourId, theme::timeSelection);
  addChildComponent(about_);
  aboutClear_.setButtonText(juce::String::fromUTF8("\xc3\x97"));
  aboutClear_.setTooltip(speak("Not about this stretch any more", "Não é mais sobre este trecho"));
  aboutClear_.onClick = [this] { picture_.clearSelection(); };
  addChildComponent(aboutClear_);
  message_.setMultiLine(true, true);
  message_.setReturnKeyStartsNewLine(false);
  message_.setFont(theme::font(13.5f));
  message_.setTextToShowWhenEmpty(speak("Tell the agent something", "Fale com o agente"), theme::textDim);
  message_.onSend = [this] { send(false); };
  addAndMakeVisible(message_);
  send_.setButtonText(speak("Send", "Enviar"));
  send_.setTooltip(speak("The agent gets it with its next command and goes on working (Enter)", "O agente recebe junto com o próximo comando e continua trabalhando (Enter)"));
  send_.setColour(juce::TextButton::buttonColourId, theme::accent.withMultipliedBrightness(0.75f));
  send_.onClick = [this] { send(false); };
  addAndMakeVisible(send_);
  stopAndSend_.setButtonText(speak("Stop and send", "Parar e enviar"));
  stopAndSend_.setTooltip(speak("Ends the recording that runs, and the agent cannot go on before it has read this. Without a text it waits for you to write.",
                                "Interrompe a gravação em andamento, e o agente só continua depois de ler isto. Sem texto, ele espera você escrever."));
  stopAndSend_.setColour(juce::TextButton::buttonColourId, theme::record.withMultipliedBrightness(0.6f));
  stopAndSend_.onClick = [this] { send(true); };
  addAndMakeVisible(stopAndSend_);

  listen_.setColour(juce::TextButton::buttonColourId, theme::accent.withMultipliedBrightness(0.75f));
  listen_.setTooltip(speak("Plays the song as it is so far; the agent goes on working (Ctrl+Space)", "Toca a música como está até aqui; o agente continua trabalhando (Ctrl+Espaço)"));
  listen_.onClick = [this] { listen(); };
  addAndMakeVisible(listen_);
  listenMenu_.setButtonText(juce::String::fromUTF8("\xe2\x96\xbe"));
  listenMenu_.setTooltip(speak("Choose what to hear", "Escolher o que ouvir"));
  listenMenu_.onClick = [this] { showListenMenu(); };
  addAndMakeVisible(listenMenu_);
  playBar_.onSeek = [this](double seconds) { player_.seek(seconds); };
  addAndMakeVisible(playBar_);
  next_.setButtonText(speak("Next", "Próxima"));
  next_.setTooltip(speak("On to the recording that waits", "Passa para a gravação que está esperando"));
  next_.onClick = [this] { player_.next(); };
  addAndMakeVisible(next_);
  recordings_.setOn(settings_.sound);
  recordings_.onClick = [this] { setRecordingsHeard(!settings_.sound); };
  addAndMakeVisible(recordings_);
  volume_.setSliderStyle(juce::Slider::LinearHorizontal);
  volume_.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
  volume_.setRange(0, 1);
  volume_.setValue(settings_.volume, juce::dontSendNotification);
  volume_.setTooltip(speak("Volume", "Volume"));
  volume_.onValueChange = [this] {
    settings_.volume = volume_.getValue();
    player_.setVolume(settings_.volume);
    if (!volume_.isMouseButtonDown() && volume_.hasKeyboardFocus(false)) volume_.onDragEnd();  // the arrow keys
  };
  volume_.onDragEnd = [this] { changeSettings([volume = settings_.volume](live::Settings& settings) { settings.volume = volume; }); };
  addAndMakeVisible(volume_);
  player_.setVolume(settings_.volume);
  for (juce::Component* button : std::initializer_list<juce::Component*>{&open_, &more_, &aboutClear_, &send_, &stopAndSend_, &listen_, &listenMenu_, &next_, &recordings_, &volume_})
    makeReachable(*button);

  model_.onChange = [this] { update(); };
  model_.onRequest = [this](const json& what) { request(what); };
  update();
  startTimerHz(kTimerHz);
  setSize(1080, 720);
}

LiveComponent::~LiveComponent() {
  stopTimer();
  model_.onChange = nullptr;
  model_.onRequest = nullptr;
  setLookAndFeel(nullptr);
}

// --- what is shown -----------------------------------------------------------------------

void LiveComponent::showAbout() {
  const juce::String about = picture_.about();
  about_.setText(about.isEmpty() ? juce::String() : speak("About: ", "Sobre: ") + about, juce::dontSendNotification);
}

void LiveComponent::choose(const std::vector<std::string>& keys) {
  later_.reset();
  chosen_ = keys;
  chosenAt_ = live::nowMs();
  model_.follow(chosen_);
  update();
}

void LiveComponent::followSong() {
  const auto& songs = snapshot_->view.songs;
  song_ = songs.empty() ? nullptr : snapshot_->view.find(chosen_);
  if (songs.empty()) return;
  const live::Song& newest = songs.front();
  if (song_ == nullptr) {
    song_ = &newest;
    chosenAt_ = 0;
  }
  const std::int64_t now = live::nowMs();
  // The one that the human chose stays while they are at it, and so does one they write about or
  // listen to.
  const bool chosen = chosenAt_ > 0 && std::max(chosenAt_, song_->lastWork) + kStayWithChosenMs > now;
  const bool talking = !message_.isEmpty() || picture_.about().isNotEmpty() || isListening() ||
                       std::any_of(song_->messages.begin(), song_->messages.end(), [&](const live::Message& message) {
                         return message.holds() || (message.byKind == "human" && message.replies.empty() && message.at + kStayForAnswerMs > now);
                       });
  // It is over, and the agents are at the next one; or they have been for a while.
  const bool left = !song_->running() && !newest.doing.empty();
  if (song_ != &newest && !chosen && !talking && song_->doing.empty() && (left || song_->lastWork + kStayWithSongMs < newest.lastWork)) {
    song_ = &newest;
    chosenAt_ = 0;
  }
  if (song_->keys != chosen_) {
    chosen_ = song_->keys;
    model_.follow(chosen_);
  }
}

void LiveComponent::update() {
  snapshot_ = model_.snapshot();
  followSong();
  title_.setText(song_ != nullptr ? toJuce(song_->title) : juce::String("MaxDaw Live"), juce::dontSendNotification);
  if (onTitle) onTitle(song_ != nullptr ? toJuce(song_->title) : juce::String());

  // Those last worked on. New ones come first; the others stay where they are, for the human may
  // be about to click on one.
  std::vector<ChipRow::Chip> songs;
  std::vector<std::string> order;
  for (const live::Song& song : snapshot_->view.songs) {
    if (order.size() == kMostSongs || song.keys.empty()) continue;
    order.push_back(song.keys.front());
    if (&song != song_) songs.push_back({song.keys.front(), toJuce(song.title), false, !song.doing.empty()});
  }
  const auto before = [this](const std::string& a, const std::string& b) {
    const auto placeOf = [this](const std::string& id) {
      const auto found = std::find(songOrder_.begin(), songOrder_.end(), id);
      return found == songOrder_.end() ? -1 : found - songOrder_.begin();
    };
    return placeOf(a) < placeOf(b);
  };
  std::stable_sort(songs.begin(), songs.end(), [&](const ChipRow::Chip& a, const ChipRow::Chip& b) { return before(a.id, b.id); });
  std::stable_sort(order.begin(), order.end(), before);
  songOrder_ = std::move(order);
  const juce::String caption = songs.empty() ? juce::String() : speak("Others:", "Outras:");
  songs_.show(caption, std::move(songs));

  now_.show(song_, *snapshot_);
  picture_.show(song_, *snapshot_);
  showAbout();
  feed_.show(song_);
  open_.setVisible(openableHost() != nullptr);
  message_.setEnabled(song_ != nullptr);
  send_.setEnabled(song_ != nullptr);
  stopAndSend_.setEnabled(song_ != nullptr);
  hearNewRecordings();
  if (later_ && isShown(snapshot_->followed)) hear(later_->now);
  showPlayback();
  showParts();
  updateNotice();
  resized();
}

void LiveComponent::showPlayback() {
  TakePlayer::State state = player_.state();
  if (!state.id.empty()) state.label = songInFront(state.song) + state.label;
  playBar_.show(state);
  feed_.setPlaying(state.id);
  const bool plays = state.asked && !state.id.empty();
  listen_.setButtonText(plays ? speak("Stop", "Parar") : speak("Hear the song", "Ouvir a música"));
  if (const bool next = !state.next.isEmpty() || (!state.id.empty() && !state.asked); next != next_.isEnabled()) {
    next_.setEnabled(next);
    resized();
  }
}

void LiveComponent::showParts() {
  std::vector<ChipRow::Chip> parts;
  if (song_ != nullptr)
    for (const live::Take& take : song_->parts) parts.push_back({take.id, toJuce(take.what), take.id == player_.state().id, false});
  const juce::String caption = parts.empty() ? juce::String() : speak("Finished parts:", "Partes prontas:");
  parts_.show(caption, std::move(parts));
}

void LiveComponent::timerCallback() {
  ++ticks_;
  showPlayback();
  if (ticks_ % 3 == 0) showParts();
  const NowRenderer::Status status = renderer_.status();
  if (status.take) {
    renderer_.taken();
    rendered(*status.take, std::vector<std::string>(rendering_.keys));
  } else if (status.error.isNotEmpty()) {
    renderer_.taken();
    fail(songInFront(rendering_.keys) + status.error);
  }
  // Its projects should have been there long ago.
  if (later_ && live::nowMs() - later_->at > kReadMs) {
    const bool now = later_->now;
    later_.reset();
    now ? renderNow() : playSong();
  }
  updateNotice();
  if (ticks_ % kTimerHz == 0) {
    updateSettings();
    // "Between two recordings" becomes "nothing is running" without anything being written.
    now_.show(song_, *snapshot_);
  }
}

void LiveComponent::updateSettings() {
  if (!unsaved_.empty()) {
    changeSettings({});  // what the human chose counts until it can be written down
    return;
  }
  const live::Settings now = live::settings();
  if (now == settings_ || volume_.isMouseButtonDown()) return;
  const bool sound = now.sound != settings_.sound;
  const bool onTop = now.onTop != settings_.onTop;
  settings_ = now;
  recordings_.setOn(now.sound);
  volume_.setValue(now.volume, juce::dontSendNotification);
  player_.setVolume(now.volume);
  if (sound && !now.sound) player_.stopOffered();
  if (onTop && onAlwaysOnTop) onAlwaysOnTop(now.onTop);
}

void LiveComponent::changeSettings(Change change) {
  const bool again = change == nullptr;
  if (!again) unsaved_.push_back(std::move(change));
  try {
    live::changeSettings([this](live::Settings& settings) {
      for (const Change& each : unsaved_) each(settings);
    });
    unsaved_.clear();
  } catch (const std::exception& error) {
    if (!again) fail(speak("What you chose cannot be saved yet: ", "Ainda não deu para salvar sua escolha: ") + toJuce(error.what()));
  }
}

NoticeBar::Action LiveComponent::closing(const juce::String& text) {
  return {text, [this] { askNothing(); }};
}

NoticeBar::Action LiveComponent::closing() { return closing(speak("Close", "Fechar")); }

void LiveComponent::updateNotice() {
  if (!pending_.song.empty() && !isShown(pending_.song)) pending_ = {};
  const NowRenderer::Status status = renderer_.status();
  const live::Message* unread = nullptr;
  const live::Message* holding = nullptr;
  if (song_ != nullptr)
    for (const live::Message& message : song_->messages) {
      if (message.holds()) holding = &message;
      if (message.read == 0 && message.delivered > 0 && !message.stop && message.byKind == "human" && live::nowMs() - message.delivered > kUnreadHintMs &&
          song_->lastWork > message.delivered && silenced_.count(message.id) == 0)
        unread = &message;
    }
  const bool wasVisible = notice_.isVisible();
  bool changed = false;
  // The answer to what the human has just done comes first, and in time makes way. But that the
  // work waits for them they always see, unless something went wrong or they have asked for
  // something else since.
  if (holding != nullptr && ((pending_.at <= holding->at && pending_.key != "error") || live::nowMs() - pending_.at >= kJustAskedMs)) pending_ = {};
  const bool asks = !pending_.key.empty();
  const bool justAsked = asks && live::nowMs() - pending_.at < kJustAskedMs;
  const juce::String rendering = !status.running ? juce::String() : songInFront(rendering_.keys) + status.text + (status.fraction >= 0 ? " " + juce::String(juce::roundToInt(status.fraction * 100)) + "%" : ellipsis());
  const NoticeBar::Action cancel{speak("Cancel", "Cancelar"), [this] { renderer_.cancel(); }};
  if (holding != nullptr && !justAsked) {
    const NoticeBar::Action goesOn{speak("Go on", "Pode continuar"), [this] { goOn(); }};
    if (status.running)
      changed = notice_.show("hold:" + holding->id, speak("The work waits for you. ", "O trabalho espera você. ") + rendering, {goesOn, cancel}, status.fraction);
    else
      changed = notice_.show("hold:" + holding->id,
                             holding->delivered > 0 ? speak("The work has stopped and waits for what you write.", "O trabalho parou e espera o que você escrever.")
                                                    : speak("The agent stops at its next command and waits for what you write.", "O agente para no próximo comando e espera o que você escrever."),
                             {goesOn});
  } else if (asks && (justAsked || (!status.running && unread == nullptr))) {
    changed = notice_.show(pending_.key, pending_.text, pending_.actions);
  } else if (status.running) {
    changed = notice_.show("now", rendering, {cancel}, status.fraction);
  } else if (unread != nullptr) {
    const std::string id = unread->id;
    changed = notice_.show("unread:" + id, speak("The agent got your message, but has not read it: ", "O agente recebeu sua mensagem, mas ainda não leu: ") + quoted(unread->text),
                           {{speak("Stop the agent", "Parar o agente"),
                             [this, id] {
                               try {
                                 live::makeStop(id);
                                 silenced_.insert(id);
                                 model_.refresh();
                               } catch (const std::exception& error) {
                                 fail(speak("The agent could not be stopped: ", "Não deu para parar o agente: ") + toJuce(error.what()));
                               }
                             }},
                            {speak("Wait", "Esperar"), [this, id] { silenced_.insert(id); }}});
  } else {
    notice_.hide();
  }
  notice_.setVisible(!notice_.key().empty());
  if (changed || notice_.isVisible() != wasVisible) resized();
}

void LiveComponent::ask(Pending pending) {
  pending_ = std::move(pending);
  pending_.at = live::nowMs();
  if (notice_.key() == pending_.key) notice_.hide();  // the same words, but its buttons may do another thing
  updateNotice();
}

void LiveComponent::askAboutSong(Pending pending) {
  if (song_ != nullptr) pending.song = song_->keys;
  ask(std::move(pending));
}

void LiveComponent::fail(const juce::String& text) { ask({"error", text, {closing()}}); }

// --- hearing -----------------------------------------------------------------------------

juce::String LiveComponent::nameOf(const live::Take& take) const {
  if (rendered_ && take.id == rendered_->take.id) return toJuce(take.what) + juce::String::fromUTF8(" \xc2\xb7 ") + clockText(take.at);
  if (take.kind == live::Take::Kind::Mix) return speak("Mix of ", "Mixagem de ") + clockText(take.at);
  return toJuce(take.what);
}

TakePlayer::Item LiveComponent::itemOf(std::vector<live::Take> takes, juce::String label) const {
  TakePlayer::Item item;
  item.id = takes.empty() ? std::string() : takes.size() == 1 ? takes.front().id : std::string("parts");
  item.label = std::move(label);
  item.takes = std::move(takes);
  if (song_ != nullptr) item.song = song_->keys;
  return item;
}

void LiveComponent::hearNewRecordings() {
  if (song_ == nullptr) return;
  const live::Take* newest = nullptr;
  for (const auto* all : {&song_->recordings, &song_->mixes})
    for (const live::Take& take : *all)
      if (!take.handed && take.at > heardUpTo_ && (newest == nullptr || take.at > newest->at)) newest = &take;
  if (newest == nullptr) return;
  heardUpTo_ = newest->at;
  // First there was only the agent's own file, now there is the copy of the same take.
  const bool same = newest->ours && !offered_.ours && !newest->source.empty() && newest->source == offered_.source && newest->at - offered_.at < kSameTakeMs;
  // What was made while the human was at another song is not played when they come to this one.
  const bool old = live::nowMs() - newest->at > kJustRecordedMs;
  if (same) offered_ = *newest;
  if (same || old || !settings_.sound || (options_.quiet && options_.quiet())) return;
  offered_ = *newest;
  player_.offer(itemOf({*newest}, speak("Recording: ", "Gravação: ") + nameOf(*newest)));
}

void LiveComponent::setRecordingsHeard(bool heard) {
  // Silence first, whatever becomes of the rest.
  settings_.sound = heard;
  recordings_.setOn(heard);
  if (!heard) player_.stopOffered();
  changeSettings([heard](live::Settings& settings) { settings.sound = heard; });
  // The last one right away: that is what they want to hear.
  if (heard && song_ != nullptr && live::nowMs() - heardUpTo_ < kJustRecordedMs) {
    heardUpTo_ = std::min(heardUpTo_, live::nowMs() - kJustRecordedMs);
    offered_ = {};
    hearNewRecordings();
  }
}

const live::HostSeen* LiveComponent::wholeSongHost() const {
  if (song_ == nullptr) return nullptr;
  for (const live::HostSeen& host : song_->hosts) {
    const auto found = snapshot_->projects.find(host.pid);
    if (!host.running || found == snapshot_->projects.end()) continue;
    const auto withMusic = std::count_if(found->second->tracks.begin(), found->second->tracks.end(), [](const Track& track) { return !track.clips.empty(); });
    // One that records a single instrument is not the song.
    if (withMusic >= 2 || (withMusic == 1 && host.part.empty() && (host.song.empty() || live::isSongItself(host.project, host.song)))) return &host;
  }
  return nullptr;
}

void LiveComponent::listen() {
  const TakePlayer::State state = player_.state();
  if (state.asked && !state.id.empty())
    player_.stop();
  else
    hear(false);
}

bool LiveComponent::isListening() const {
  const TakePlayer::State state = player_.state();
  return later_ || (!state.id.empty() && isShown(state.song)) || (renderer_.status().running && isShown(rendering_.keys));
}

juce::String LiveComponent::otherTitle(const std::vector<std::string>& song) const {
  const live::Song* other = snapshot_->view.find(song);
  return other == nullptr || other == song_ ? juce::String() : toJuce(other->title);
}

juce::String LiveComponent::songInFront(const std::vector<std::string>& song) const {
  const juce::String title = otherTitle(song);
  return title.isEmpty() ? title : title + ": ";
}

void LiveComponent::hear(bool now) {
  // What there is to hear depends on the projects, and those of a song that has just been
  // chosen are still being read.
  if (song_ != nullptr && !isShown(snapshot_->followed)) {
    later_ = {now, live::nowMs()};
    return;
  }
  later_.reset();
  now ? renderNow() : playSong();
}

void LiveComponent::playSong() {
  if (song_ == nullptr) return;
  askNothing();
  const live::HostSeen* host = wholeSongHost();
  const std::vector<live::Take> takes = song_->toListenTo();
  const bool mix = !takes.empty() && takes.front().kind == live::Take::Kind::Mix;
  std::int64_t madeAt = 0;
  for (const live::Take& take : takes) madeAt = std::max(madeAt, take.at);
  const bool changed = song_->changedAt() > madeAt;
  if (host != nullptr && (!mix || changed) && !NowRenderer::usesPlugins(*snapshot_->projects.at(host->pid))) {
    startNow(*host);
    return;
  }
  if (!takes.empty()) {
    juce::String label = nameOf(takes.front());
    if (takes.size() > 1)
      label = juce::String(static_cast<int>(takes.size())) + speak(" parts together", " partes juntas");
    else if (!mix)
      label = (takes.front().handed ? speak("Finished part: ", "Parte pronta: ") : speak("Last recording: ", "Última gravação: ")) + label;
    player_.play(itemOf(takes, label));
    // What is newer than what plays now, if there is any.
    const std::vector<live::Take> parts = mix ? song_->together() : std::vector<live::Take>();
    if (std::any_of(parts.begin(), parts.end(), [&](const live::Take& take) { return take.at > madeAt; }))
      askAboutSong({"newer", speak("There are newer recordings than this mix.", "Há gravações mais novas que esta mixagem."),
           {{speak("Hear the parts together", "Ouvir as partes juntas"),
             [this, parts] {
               askNothing();
               player_.play(itemOf(parts, juce::String(static_cast<int>(parts.size())) + (parts.size() == 1 ? speak(" part", " parte") : speak(" parts together", " partes juntas"))));
             }},
            closing()}});
    else if (host != nullptr && (changed || !mix))
      askAboutSong({"newer", changed ? speak("The song has changed since this was made.", "A música mudou depois disso.") : speak("There is no mix yet.", "Ainda não há mixagem."),
           {{speak("Render the version of now", "Renderizar a versão de agora"), [this] { listenToNow(); }}, closing()}});
    return;
  }
  if (host != nullptr) {
    askAboutSong({"plugins", speak("There is no mix yet. A copy of the project can be rendered: its instruments are loaded a second time, which takes some minutes and memory. The agent goes on meanwhile.",
                          "Ainda não há mixagem. Posso renderizar uma cópia do projeto: os instrumentos são carregados outra vez, o que leva alguns minutos e ocupa memória. O agente continua trabalhando."),
         {{speak("Render it", "Renderizar"), [this] { listenToNow(); }}, closing(speak("Not now", "Agora não"))}});
    return;
  }
  if (playRendered()) return;
  askAboutSong({"nothing", speak("There is nothing to hear yet.", "Ainda não há nada para ouvir."), {closing()}});
}

void LiveComponent::listenTo(const std::string& id) {
  const TakePlayer::State state = player_.state();
  if (state.id == id) {
    player_.stop();
    return;
  }
  if (song_ == nullptr) return;
  if (const live::Take* take = song_->findTake(id)) player_.play(itemOf({*take}, nameOf(*take)));
}

void LiveComponent::listenToNow() { hear(true); }

void LiveComponent::renderNow() {
  askNothing();
  const live::HostSeen* host = wholeSongHost();
  if (host == nullptr) {
    askAboutSong({"nothing", speak("No MaxDaw has the whole song open just now.", "Nenhum MaxDaw está com a música inteira aberta agora."), {closing()}});
    return;
  }
  startNow(*host);
}

bool LiveComponent::playRendered() {
  std::error_code ec;
  if (!rendered_ || !isShown(rendered_->keys) || !std::filesystem::exists(rendered_->take.file, ec)) return false;
  player_.play(itemOf({rendered_->take}, nameOf(rendered_->take)));
  return true;
}

void LiveComponent::rendered(live::Take take, const std::vector<std::string>& song) {
  rendered_ = std::move(rendering_);
  rendered_->take = std::move(take);
  rendered_->keys = song;
  const TakePlayer::State state = player_.state();
  if (isShown(song) && (state.id.empty() || !state.asked)) {
    playRendered();
    return;
  }
  // It took minutes, and the human is at something else by now.
  const juce::String of = otherTitle(song);
  ask({"ready", (of.isEmpty() ? speak("The version of now is ready.", "A versão de agora está pronta.") : of + speak(": the version of now is ready.", ": a versão de agora está pronta.")),
       {{speak("Hear it", "Ouvir"),
         [this] {
           askNothing();
           TakePlayer::Item item = itemOf({rendered_->take}, nameOf(rendered_->take));
           item.song = rendered_->keys;
           player_.play(std::move(item));
         }},
        closing()}});
}

void LiveComponent::startNow(const live::HostSeen& host) {
  if (renderer_.isAtWork()) {
    if (isShown(rendering_.keys)) return;  // the notice says how far it is
    askAboutSong({"busy", speak("One at a time: the version of now of ", "Uma de cada vez: a versão de agora de ") + otherTitle(rendering_.keys) + speak(" is being rendered.", " está sendo renderizada."),
                  {{speak("Cancel that one", "Cancelar aquela"),
                    [this] {
                      renderer_.cancel();
                      hear(true);
                    }},
                   closing()}});
    return;
  }
  if (rendered_ && rendered_->pid == host.pid && rendered_->revision == host.revision && playRendered()) return;
  if (const juce::String problem = NowRenderer::memoryProblem(host, *snapshot_->projects.at(host.pid)); problem.isNotEmpty()) {
    askAboutSong({"memory", problem, {closing()}});
    return;
  }
  rendering_ = {{}, song_->keys, host.pid, host.revision};
  renderer_.start(host, speak("Version of now", "Versão de agora"));
  updateNotice();
}

void LiveComponent::showListenMenu() {
  if (song_ == nullptr) return;
  juce::PopupMenu menu;
  const auto play = [this](std::vector<live::Take> takes, const juce::String& label) { return [this, takes, label] { player_.play(itemOf(takes, label)); }; };
  for (std::size_t i = 0; i < std::min(kMenuMixes, song_->mixes.size()); ++i) menu.addItem(nameOf(song_->mixes[i]), play({song_->mixes[i]}, nameOf(song_->mixes[i])));
  if (const std::vector<live::Take> parts = song_->together(); parts.size() > 1) {
    const juce::String label = juce::String(static_cast<int>(parts.size())) + speak(" parts together", " partes juntas");
    menu.addItem(label, play(parts, label));
  }
  if (!song_->recordings.empty()) {
    const live::Take& last = song_->recordings.front();
    const juce::String label = speak("Last recording: ", "Última gravação: ") + nameOf(last);
    menu.addItem(label, play({last}, label));
  }
  std::error_code ec;
  if (rendered_ && isShown(rendered_->keys) && std::filesystem::exists(rendered_->take.file, ec)) menu.addItem(nameOf(rendered_->take), [this] { playRendered(); });
  if (wholeSongHost() != nullptr) {
    menu.addSeparator();
    menu.addItem(speak("Version of now (renders a copy)", "Versão de agora (renderiza uma cópia)"), [this] { listenToNow(); });
  }
  if (menu.getNumItems() == 0) menu.addItem(speak("Nothing to hear yet", "Nada para ouvir ainda"), false, false, nullptr);
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(listenMenu_));
}

// --- talking -----------------------------------------------------------------------------

void LiveComponent::send(bool stop) {
  if (song_ == nullptr) return;
  const juce::String text = message_.getText().trim();
  if (text.isEmpty() && !stop) {
    message_.grabKeyboardFocus();
    return;
  }
  // The second half of a double click would have the agents wait for more words.
  if (text.isEmpty() && live::nowMs() - stoppedAt_ < kOneClickMs) return;
  const bool sent = text.isEmpty() ? say(speak("Stop here and wait for me: I want to say something.", "Pare aqui e espere: quero falar uma coisa."), picture_.about(), true, true)
                                   : say(text, picture_.about(), stop, false);
  if (!sent) return;
  if (stop) stoppedAt_ = live::nowMs();
  // Whoever asks them to wait is about to write, maybe about what they have selected.
  if (text.isEmpty()) {
    if (message_.isShowing()) message_.grabKeyboardFocus();
    return;
  }
  message_.clear();
  picture_.clearSelection();
}

bool LiveComponent::say(const juce::String& text, const juce::String& about, bool stop, bool hold) {
  if (song_ == nullptr) return false;
  live::Message message;
  message.by = UiSettings().userName();
  message.keys = song_->keys;
  message.title = song_->title;
  message.about = toStd(about);
  message.text = toStd(text);
  message.stop = stop;
  message.hold = hold;
  try {
    live::send(std::move(message));
  } catch (const std::exception& error) {
    fail(speak("The message could not be sent: ", "A mensagem não pôde ser enviada: ") + toJuce(error.what()));
    return false;
  }
  model_.refresh();
  return true;
}

void LiveComponent::goOn() {
  if (song_ == nullptr) return;
  try {
    // By that alone they are free, whoever of them reads the words when.
    live::release(song_->keys);
  } catch (const std::exception& error) {
    fail(speak("The work could not go on: ", "Não deu para retomar o trabalho: ") + toJuce(error.what()));
    return;
  }
  say(speak("Go on.", "Pode continuar."), {}, false, false);
}

bool LiveComponent::keyPressed(const juce::KeyPress& key) {
  if (key == juce::KeyPress::escapeKey)
    picture_.clearSelection();
  else if (key == listenKey())
    listen();
  else if (key == recordingsKey())
    setRecordingsHeard(!settings_.sound);
  else
    return false;
  return true;
}

void LiveComponent::request(const json& what) {
  const std::string action = live::valueOr(what, "do", std::string());
  if (action == "show") {
    // An agent does not put it in front of a game or a film.
    const bool byAgent = live::valueOr(what, "by", std::string()) == "agent";
    if (onShow && !(byAgent && options_.quiet && options_.quiet())) onShow();
    return;
  }
  if (action == "stop") {
    later_.reset();
    player_.stop();
    renderer_.cancel();
    return;
  }
  if (action != "listen") return;
  const auto keys = live::valueOr(what, "keys", std::vector<std::string>());
  if (const live::Song* meant = snapshot_->view.find(keys); meant != nullptr && meant != song_) {
    // In the middle of a sentence, or of pointing at something, the song stays: what they are
    // about to send is for the agents of this one.
    if (!message_.isEmpty() || picture_.about().isNotEmpty()) {
      ask({"listen", toJuce(meant->title) + speak(": there is something to hear.", ": há algo para ouvir."),
           {{speak("Hear it", "Ouvir"),
             [this, what, keys] {
               askNothing();
               choose(keys);
               request(what);
             }},
            closing()}});
      return;
    }
    choose(keys);
  }
  const std::string which = live::valueOr(what, "what", std::string());
  if (which == "now") {
    listenToNow();
  } else if (which == "recording" && song_ != nullptr && !song_->recordings.empty()) {
    player_.play(itemOf({song_->recordings.front()}, nameOf(song_->recordings.front())));
  } else {
    hear(false);
  }
}

// --- the rest ----------------------------------------------------------------------------

const live::HostSeen* LiveComponent::openableHost() const {
  if (song_ == nullptr) return nullptr;
  for (const live::HostSeen& host : song_->hosts) {
    std::error_code ec;
    if (host.running && host.sound && !host.window && !host.directory.empty() && std::filesystem::is_regular_file(host.directory / kLauncherFileName, ec)) return &host;
  }
  return nullptr;
}

void LiveComponent::openProject() {
  const live::HostSeen* host = openableHost();
  if (host == nullptr) return;
  if (!spawnDetached(host->directory / kLauncherFileName, {}, host->directory, {{"MAXDAW_DATA_DIR", files::toUtf8(host->data)}}))
    fail(speak("The project could not be opened.", "Não deu para abrir o projeto."));
}

void LiveComponent::showOptions() {
  juce::PopupMenu menu;
  menu.addItem(speak("Open by itself when an agent works", "Abrir sozinha quando um agente trabalhar"), true, settings_.automatic, [this] {
    settings_.automatic = !settings_.automatic;
    changeSettings([automatic = settings_.automatic](live::Settings& settings) { settings.automatic = automatic; });
  });
  menu.addItem(speak("Keep above the other windows", "Manter por cima das outras janelas"), true, settings_.onTop, [this] {
    settings_.onTop = !settings_.onTop;
    changeSettings([onTop = settings_.onTop](live::Settings& settings) { settings.onTop = onTop; });
    if (onAlwaysOnTop) onAlwaysOnTop(settings_.onTop);
  });
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(more_));
}

void LiveComponent::paint(juce::Graphics& g) { g.fillAll(theme::background); }

int LiveComponent::noticeWidth() const {
  const int width = getWidth() - 20;
  return width >= kTwoColumnsFrom ? std::clamp(width * 2 / 5, 340, 520) : width;
}

void LiveComponent::resized() {
  auto area = getLocalBounds().reduced(10);
  auto header = area.removeFromTop(28);
  more_.setBounds(header.removeFromRight(82));
  header.removeFromRight(6);
  if (open_.isVisible()) {
    open_.setBounds(header.removeFromRight(142));
    header.removeFromRight(6);
  }
  const int titleWidth = std::min(header.getWidth() / 2, juce::GlyphArrangement::getStringWidthInt(title_.getFont(), title_.getText()) + 18);
  title_.setBounds(header.removeFromLeft(titleWidth));
  header.removeFromLeft(8);
  songs_.setBounds(header.withSizeKeepingCentre(header.getWidth(), ChipRow::heightOfRows(1)));
  area.removeFromTop(kGap);

  auto bottom = area.removeFromBottom(34);
  area.removeFromBottom(kGap);
  const bool narrow = bottom.getWidth() < 760;
  listen_.setBounds(bottom.removeFromLeft(narrow ? 112 : 136));
  listenMenu_.setBounds(bottom.removeFromLeft(26).withTrimmedLeft(2));
  bottom.removeFromLeft(kGap);
  volume_.setBounds(bottom.removeFromRight(narrow ? 64 : 100));
  recordings_.setBounds(bottom.removeFromRight(118));
  bottom.removeFromRight(6);
  // What is playing needs the room more than a button that does nothing.
  next_.setVisible(next_.isEnabled() || bottom.getWidth() >= kNextFrom);
  if (next_.isVisible()) {
    next_.setBounds(bottom.removeFromRight(72));
    bottom.removeFromRight(kGap);
  }
  playBar_.setBounds(bottom);

  // Two columns, what happens and what is said, when there is room.
  const bool columns = area.getWidth() >= kTwoColumnsFrom;
  auto talk = columns ? area.removeFromRight(noticeWidth()) : area;
  if (columns) area.removeFromRight(kGap);

  auto writing = talk.removeFromBottom(58);
  if (!columns) area = talk;
  auto buttons = writing.removeFromRight(126);
  send_.setBounds(buttons.removeFromTop(28));
  stopAndSend_.setBounds(buttons.removeFromBottom(28));
  writing.removeFromRight(6);
  message_.setBounds(writing);
  auto& above = columns ? talk : area;
  // The line takes its room from the picture when there is one column, and the lanes must not
  // move under a mouse that is held down.
  const bool about = !columns && picture_.isDragging() ? about_.isVisible() : about_.getText().isNotEmpty();
  about_.setVisible(about);
  aboutClear_.setVisible(about);
  if (about) {
    auto line = above.removeFromBottom(24);
    aboutClear_.setBounds(line.removeFromRight(24).reduced(1));
    about_.setBounds(line);
  }
  above.removeFromBottom(kGap);
  if (notice_.isVisible()) {
    notice_.setBounds(above.removeFromBottom(notice_.heightFor(above.getWidth())));
    above.removeFromBottom(kGap);
  }

  // When a lot happens in a small window, the song stays visible: the lists get shorter.
  const int feedLeast = columns ? 0 : kLeastFeed + kGap;
  const int partsLeast = parts_.isEmpty() ? 0 : ChipRow::heightOfRows(1) + kGap;
  now_.setBounds(area.removeFromTop(std::clamp(area.getHeight() - kGap - kLeastPicture - feedLeast - partsLeast, now_.leastHeight(), now_.heightNeeded())));
  area.removeFromTop(kGap);
  if (!parts_.isEmpty()) {
    const int room = std::min(area.getHeight() - kLeastPicture - feedLeast - kGap, area.getHeight() / 3);
    const int rows = ChipRow::rowsIn(std::min(room, parts_.heightFor(area.getWidth())));
    parts_.setBounds(area.removeFromBottom(ChipRow::heightOfRows(rows)));
    area.removeFromBottom(kGap);
  } else {
    parts_.setBounds({});
  }
  if (columns) {
    feed_.setBounds(talk);
  } else {
    // Above the parts, below the picture.
    feed_.setBounds(area.removeFromBottom(std::clamp(std::max(110, area.getHeight() * 2 / 5), kLeastFeed, std::max(kLeastFeed, area.getHeight() - kGap - kLeastPicture))));
    area.removeFromBottom(kGap);
  }
  pictureView_.setBounds(area);
  const int needed = picture_.heightNeeded();
  const bool scrolls = needed > area.getHeight();
  picture_.setSize(area.getWidth() - (scrolls ? pictureView_.getScrollBarThickness() : 0), std::max(needed, area.getHeight()));
}

}  // namespace maxdaw::ui
