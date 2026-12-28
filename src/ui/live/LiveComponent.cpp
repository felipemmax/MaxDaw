#include "ui/live/LiveComponent.h"

#include <algorithm>
#include <system_error>
#include <utility>

#include "core/commands/CommandError.h"
#include "core/live/Instruments.h"
#include "core/live/Language.h"
#include "core/live/LiveShortcut.h"
#include "core/live/Messages.h"
#include "core/session/ProjectFolder.h"
#include "core/util/DetachedProcess.h"
#include "core/util/Files.h"
#include "ui/Theme.h"
#include "ui/util/UiSettings.h"
#include "ui/util/UiText.h"

namespace maxdaw::ui {

namespace {

constexpr int kTimerHz = 20;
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
constexpr std::size_t kLiveKnown = 32;
constexpr std::size_t kNamedLines = 2;  // of those that are heard alone
constexpr std::int64_t kOneClickMs = 1500;       // a second one comes by mistake
constexpr std::size_t kMenuMixes = 5;
constexpr std::size_t kMostSongs = 20;
constexpr int kQuoted = 60;  // characters of a message
constexpr int kLeastPicture = 52;
constexpr int kLeastFeed = 48;
constexpr int kPad = 8;  // inside of a card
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
    : options_(std::move(options)), settings_(live::settings()), snapshot_(std::make_shared<LiveModel::Snapshot>()), heardUpTo_(live::nowMs()), player_(options_.sound), renderer_(options_.program),
      live_(speak("Live", "Ao vivo"), look::record,
            {speak("You hear each recording while the agent makes it. Click to stop that (Ctrl+M).", "Você ouve cada gravação enquanto o agente a faz. Clique para parar (Ctrl+M)."),
             speak("Hear each recording while the agent makes it (Ctrl+M)", "Ouvir cada gravação enquanto o agente a faz (Ctrl+M)")}),
      withSong_(speak("With the song", "Com a música"), look::violet,
                {speak("What is being recorded is heard together with the other instruments. Click to hear it alone.", "O que está sendo gravado toca junto com os outros instrumentos. Clique para ouvir só a gravação."),
                 speak("Live, the other instruments play along with what is being recorded", "No modo ao vivo, os outros instrumentos tocam junto com o que está sendo gravado")}) {
  setLookAndFeel(&look_);
  setOpaque(true);
  setWantsKeyboardFocus(true);

  title_.setFont(theme::font(21.0f, true));
  title_.setMinimumHorizontalScale(1.0f);
  addAndMakeVisible(title_);
  state_.setFont(theme::font(12.5f));
  state_.setColour(juce::Label::textColourId, look::textDim);
  state_.setMinimumHorizontalScale(1.0f);
  addAndMakeVisible(state_);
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

  addAndMakeVisible(thought_);
  strip_.onPlay = [this] {
    if (isSong(player_.state()))
      player_.stop();
    else
      hearSong();
  };
  strip_.onSeek = [this](double seconds) { listenFrom(seconds); };
  strip_.onAll = [this] { hearAll(); };
  addAndMakeVisible(strip_);
  pictureView_.setViewedComponent(&picture_, false);
  pictureView_.setScrollBarsShown(true, false);
  pictureView_.setScrollBarThickness(9);
  addAndMakeVisible(pictureView_);
  picture_.onPlay = [this](const std::string& line) { listenToLine(line); };
  picture_.onMute = [this](const std::string& line) { mute(line); };
  picture_.onSolo = [this](const std::string& line) { hearAlone(line); };
  waves_.onChange = [this] {
    picture_.wavesChanged();
    strip_.wavesChanged();
  };
  picture_.onSelection = [this] {
    showAbout();
    resized();
    if (about_.getText().isNotEmpty() && message_.isShowing()) message_.grabKeyboardFocus();  // what to say about it
  };
  feed_.onPlay = [this](const std::string& take) { listenTo(take); };
  addAndMakeVisible(feed_);
  addChildComponent(notice_);

  about_.setFont(theme::font(12.0f));
  about_.setColour(juce::Label::textColourId, look::violet.brighter(0.4f));
  addChildComponent(about_);
  aboutClear_.setButtonText(juce::String::fromUTF8("\xc3\x97"));
  aboutClear_.setTooltip(speak("Not about this stretch any more", "Não é mais sobre este trecho"));
  aboutClear_.onClick = [this] { picture_.clearSelection(); };
  addChildComponent(aboutClear_);
  message_.setMultiLine(true, true);
  message_.setReturnKeyStartsNewLine(false);
  message_.setFont(theme::font(13.5f));
  message_.setTextToShowWhenEmpty(speak("Tell the agent something", "Fale com o agente"), look::textFaint);
  message_.onSend = [this] { send(false); };
  addAndMakeVisible(message_);
  send_.setButtonText(speak("Send", "Enviar"));
  send_.setTooltip(speak("The agent gets it with its next command and goes on working (Enter)", "O agente recebe junto com o próximo comando e continua trabalhando (Enter)"));
  send_.setColour(juce::TextButton::buttonColourId, look::violet.withMultipliedBrightness(0.72f));
  send_.onClick = [this] { send(false); };
  addAndMakeVisible(send_);
  stopAndSend_.setButtonText(speak("Stop and send", "Parar e enviar"));
  stopAndSend_.setTooltip(speak("Ends the recording that runs, and the agent cannot go on before it has read this. Without a text it waits for you to write.",
                                "Interrompe a gravação em andamento, e o agente só continua depois de ler isto. Sem texto, ele espera você escrever."));
  stopAndSend_.setColour(juce::TextButton::buttonColourId, look::record.withMultipliedBrightness(0.55f));
  stopAndSend_.onClick = [this] { send(true); };
  addAndMakeVisible(stopAndSend_);

  listen_.setColour(juce::TextButton::buttonColourId, look::violet.withMultipliedBrightness(0.72f));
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
  live_.setOn(settings_.sound);
  live_.onClick = [this] { setRecordingsHeard(!settings_.sound); };
  addAndMakeVisible(live_);
  withSong_.setOn(settings_.withSong);
  withSong_.onClick = [this] { setWithSong(!settings_.withSong); };
  addAndMakeVisible(withSong_);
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
  for (juce::Component* button : std::initializer_list<juce::Component*>{&open_, &more_, &aboutClear_, &send_, &stopAndSend_, &listen_, &listenMenu_, &next_, &live_, &withSong_, &volume_})
    makeReachable(*button);

  model_.onChange = [this] { update(); };
  model_.onRequest = [this](const json& what) { request(what); };
  update();
  startTimerHz(kTimerHz);
  setSize(1240, 780);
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
  // An agent's copy of a project has the same name: then its folder tells them apart.
  for (ChipRow::Chip& chip : songs) {
    const auto& all = snapshot_->view.songs;
    if (std::count_if(all.begin(), all.end(), [&](const live::Song& song) { return toJuce(song.title) == chip.text; }) < 2) continue;
    const live::Song* song = snapshot_->view.find({chip.id});
    // One that agents have named is that song, wherever its projects are.
    if (chip.id.rfind("project:", 0) != 0) continue;
    const auto host = std::find_if(song->hosts.begin(), song->hosts.end(), [](const live::HostSeen& each) { return !each.directory.empty(); });
    if (host != song->hosts.end()) chip.text += " (" + toJuce(files::toUtf8(host->directory.filename())) + ")";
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

  thought_.show(song_, *snapshot_);
  picture_.show(song_, *snapshot_);
  showAbout();
  feed_.show(song_);
  open_.setVisible(openableHost() != nullptr);
  message_.setEnabled(song_ != nullptr);
  send_.setEnabled(song_ != nullptr);
  stopAndSend_.setEnabled(song_ != nullptr);
  // Its first name can become another one: a song is known by all of its names.
  for (auto& [keys, hears] : hearings_)
    if (isShown(keys)) keys = song_->keys;
  hearNewRecordings();
  if (later_ && isShown(snapshot_->followed)) begin(*std::exchange(later_, std::nullopt));
  updateNotice();
  resized();
  showSong();
  showPlayback();
}

void LiveComponent::showSong() {
  juce::StringArray state;
  if (song_ != nullptr) {
    const auto& lines = picture_.lanes();
    const auto heard = std::count_if(lines.begin(), lines.end(), [](const SongLine& line) { return line.isHeard(); });
    if (!lines.empty()) {
      const juce::String all(static_cast<int>(lines.size()));
      state.add(heard == static_cast<std::ptrdiff_t>(lines.size()) ? all + (lines.size() == 1 ? speak(" instrument, recorded", " instrumento, gravado") : speak(" instruments, all recorded", " instrumentos, todos gravados"))
                : heard == 0 ? all + (lines.size() == 1 ? speak(" instrument", " instrumento") : speak(" instruments", " instrumentos"))
                             : juce::String(static_cast<int>(heard)) + speak(" of ", " de ") + all + speak(" instruments recorded", " instrumentos gravados"));
    }
    if (const auto mix = newestMix()) state.add(speak("last mix ", "última mixagem ") + clockText(mix->at));
  }
  state_.setText(state.joinIntoString(juce::String::fromUTF8("  \xc2\xb7  ")), juce::dontSendNotification);

  const TakePlayer::Hearing hears = hearing();
  picture_.setHearing(hears);
  const auto mix = shownMix();
  std::optional<Sweep> making = mixInWork();
  strip_.show(picture_.song(), picture_.scale(), mix, heardNow());
  std::vector<SongWaves::Wanted> wanted = picture_.wavesWanted();
  // What is being made comes first, then the song itself.
  if (making && !making->take.id.empty()) wanted.insert(wanted.begin(), SongWaves::of(making->take));
  strip_.setMaking(std::move(making));
  const auto after = std::find_if(wanted.begin(), wanted.end(), [](const SongWaves::Wanted& file) { return !file.growing; });
  if (mix) wanted.insert(after, SongWaves::of(*mix));
  waves_.want(std::move(wanted));
}

std::optional<Sweep> LiveComponent::mixInWork() const {
  std::optional<Sweep> found;
  if (song_ == nullptr) return found;
  // Of two, that of the project which is the song.
  const live::HostSeen* main = picture_.song().main;
  for (const live::Doing& doing : song_->doing)
    if (doing.ofSong && (!found || (main != nullptr && doing.pid == main->pid)))
      if (std::optional<Sweep> one = Sweep::of(doing, *snapshot_)) found = std::move(one);
  return found;
}

// Not all lanes fit: the one where the agent goes on to work comes into view, but not while the
// human has the mouse on them.
void LiveComponent::followWork() {
  const std::string lane = picture_.laneAtWork();
  if (lane.empty() || lane == followedLane_ || picture_.isDragging() || pictureView_.isMouseOver(true)) return;
  followedLane_ = lane;
  const auto& lanes = picture_.lanes();
  const auto found = std::find_if(lanes.begin(), lanes.end(), [&](const SongLine& each) { return each.key == lane; });
  if (found == lanes.end()) return;
  const auto area = picture_.boundsOf(static_cast<int>(found - lanes.begin()));
  if (!pictureView_.getViewArea().getVerticalRange().contains(area.getVerticalRange()))
    pictureView_.setViewPosition(0, std::max(0, area.getCentreY() - pictureView_.getViewHeight() / 2));
}

void LiveComponent::showPlayback() {
  TakePlayer::State state = player_.state();
  if (std::string plays = isSong(state) ? state.id + " " + toStd(state.label) : std::string(); plays != stripShows_) {
    stripShows_ = std::move(plays);
    showSong();
  }
  const bool here = !state.id.empty() && isShown(state.song);
  Playback playback;
  if (here) {
    playback.id = state.id;
    playback.at = state.from + state.position;
    // Where an older recording of a few bars begins is not known.
    const live::Take* take = song_->findTake(state.id);
    playback.placed = state.length > 0 && (take == nullptr || take->startBeat <= 0 || take->startSec > 0);
    playback.levels = state.levels;
    if (isSong(state))
      for (const auto& [line, with] : played_.with)
        if (const auto level = playback.levels.find(with); level != playback.levels.end()) playback.levels[line] = level->second;
    if (const auto recorded = liveLines_.find(state.id); recorded != liveLines_.end() && !recorded->second.empty())
      if (const auto level = playback.levels.find(*recorded->second.begin()); level != playback.levels.end())
        for (const std::string& line : recorded->second) playback.levels[line] = level->second;
  }
  picture_.setPlayback(playback);
  strip_.setPlayback(playback, isSong(state), hearing().isAll(), here ? state.level : 0.0f);
  thought_.setLevel(here ? state.level : 0.0f);
  live_.setBusy(!state.id.empty() && !state.asked);
  // Once the human plays it by itself, it is heard whatever is muted in the song.
  if (here && !state.asked)
    if (const auto recorded = liveLines_.find(state.id); recorded != liveLines_.end() && !recorded->second.empty()) {
      const TakePlayer::Hearing hears = hearing();
      const auto isIn = [](const std::set<std::string>& lines) { return [&lines](const std::string& line) { return lines.count(line) != 0; }; };
      const std::set<std::string>& lines = recorded->second;
      if (settings_.withSong && !hears.soloed.empty() ? std::none_of(lines.begin(), lines.end(), isIn(hears.soloed)) : std::all_of(lines.begin(), lines.end(), isIn(hears.muted)))
        state.label += speak(" (muted)", " (mudo)");
    }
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

void LiveComponent::timerCallback() {
  ++ticks_;
  followWork();
  showPlayback();
  const NowRenderer::Status status = renderer_.status();
  if (status.take) {
    renderer_.taken();
    rendering_.take = *status.take;
    rendering_.tracks = status.tracks;
    rendered(std::exchange(rendering_, {}));
  } else if (status.error.isNotEmpty()) {
    renderer_.taken();
    fail(songInFront(rendering_.keys) + status.error);
  }
  // Its projects should have been there long ago.
  if (later_ && live::nowMs() - later_->at > kReadMs) begin(*std::exchange(later_, std::nullopt));
  updateNotice();
  if (ticks_ % kTimerHz == 0) {
    updateSettings();
    // "Between two recordings" becomes "nothing is running" without anything being written.
    thought_.show(song_, *snapshot_);
  }
}

void LiveComponent::updateSettings() {
  if (!unsaved_.empty()) {
    changeSettings({});  // what the human chose counts until it can be written down
    return;
  }
  const live::Settings now = live::settings(settings_);
  if (now == settings_ || volume_.isMouseButtonDown()) return;
  const bool sound = now.sound != settings_.sound;
  const bool withSong = now.withSong != settings_.withSong;
  const bool onTop = now.onTop != settings_.onTop;
  settings_ = now;
  live_.setOn(now.sound);
  withSong_.setOn(now.withSong);
  volume_.setValue(now.volume, juce::dontSendNotification);
  player_.setVolume(now.volume);
  if (sound && !now.sound) player_.stopOffered();
  if (withSong) setWithSong(now.withSong);
  if (onTop && onAlwaysOnTop) onAlwaysOnTop(now.onTop);
}

void LiveComponent::changeSettings(Change change) {
  const bool again = change == nullptr;
  if (!again) unsaved_.push_back(std::move(change));
  try {
    live::changeSettings(
        [this](live::Settings& settings) {
          for (const Change& each : unsaved_) each(settings);
        },
        settings_);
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

SongLines::Voices LiveComponent::voicesOf(const std::optional<live::Take>& mix) const {
  if (song_ == nullptr) return {};
  if (mix && rendered_ && mix->id == rendered_->take.id && !rendered_->tracks.empty()) return picture_.song().voices(*song_, tracksOf(*rendered_));
  return picture_.song().voices(*song_);
}

// Of the host whose project it is. The agent can have closed that project since, and opened it again
// there or in another host.
SongLines::Rendered LiveComponent::tracksOf(const Rendered& version) const {
  SongLines::Rendered out{version.pid, version.number, version.tracks, version.names};
  const auto isShownOf = [this](long long pid, std::optional<int> number) {
    const auto& lines = picture_.lanes();
    return std::any_of(lines.begin(), lines.end(), [&](const SongLine& line) {
      return std::any_of(line.sources.begin(), line.sources.end(), [&](const SongLine::Source& source) { return source.pid == pid && source.number == number.value_or(source.number); });
    });
  };
  if (version.directory.empty() || isShownOf(version.pid, version.number)) return out;
  for (const live::HostSeen& host : song_->hosts)
    if (host.directory == version.directory && isShownOf(host.pid, std::nullopt)) {
      out.pid = host.pid;
      out.number = -1;
      break;
    }
  return out;
}

SongLines::Voices LiveComponent::voices() const {
  const TakePlayer::State state = player_.state();
  if (!isSong(state)) return voicesOf(newestMix());
  if (played_.chosen) return {.with = played_.with};
  SongLines::Voices own = voicesOf(played_.mix);
  // What plays has these, whatever has been recorded or rendered since it began.
  for (const auto& [line, with] : played_.with) own.with[line] = with;
  return own;
}

std::optional<live::Take> LiveComponent::newestMix() const {
  if (song_ == nullptr) return std::nullopt;
  std::error_code ec;
  const bool ours = rendered_ && isShown(rendered_->keys) && std::filesystem::exists(rendered_->take.file, ec);
  if (ours && (song_->mixes.empty() || song_->mixes.front().at <= rendered_->take.at)) return rendered_->take;
  if (song_->mixes.empty()) return std::nullopt;
  return song_->mixes.front();
}

std::optional<live::Take> LiveComponent::shownMix() const { return isSong(player_.state()) ? played_.mix : newestMix(); }

std::string LiveComponent::fitHearing(const SongLines::Voices& own) {
  // What cannot be muted here is not: the human would believe the lamp of its line.
  TakePlayer::Hearing hears = hearing();
  std::string lost;
  for (std::set<std::string>* lines : {&hears.muted, &hears.soloed}) {
    std::set<std::string> all;  // with those that are heard together with them by now
    for (const std::string& line : *lines) {
      if (own.with.count(line) != 0)
        all.merge(heardWith(line, own));
      else if (picture_.song().find(line) != nullptr)
        lost = line;
    }
    *lines = std::move(all);
  }
  if (hears != hearing()) {
    keepHearing(std::move(hears));
    showSong();
  }
  return lost;
}

void LiveComponent::playSongOf(std::optional<live::Take> mix, juce::String label) {
  SongLines::Voices own = voicesOf(mix);
  const std::string lost = fitHearing(own);
  TakePlayer::Item item = itemOf(own.takes, std::move(label));
  item.lines = std::move(own.lines);
  item.tracks = std::move(own.tracks);
  if (mix) {
    item.id = mix->id;
    if (item.takes.empty())
      item.takes = {*mix};
    else
      item.mix = mix;
  }
  playItem(std::move(item));
  played_.mix = std::move(mix);
  played_.with = std::move(own.with);
  if (!lost.empty()) sayNotAlone(lost);
}

TakePlayer::Item LiveComponent::partsOf(std::vector<live::Take> parts) const {
  const juce::String count(static_cast<int>(parts.size()));
  TakePlayer::Item item = itemOf(std::move(parts), count + (count == "1" ? speak(" part", " parte") : speak(" parts together", " partes juntas")));
  const auto& lines = picture_.lanes();
  for (const live::Take& take : item.takes) {
    const auto line = std::find_if(lines.begin(), lines.end(), [&](const SongLine& each) { return each.take == take.id; });
    item.lines.push_back(line != lines.end() ? line->line : files::lowerCase(take.what));
  }
  return item;
}

void LiveComponent::playParts(TakePlayer::Item parts) {
  SongLines::Voices own;
  for (std::size_t i = 0; i < parts.takes.size(); ++i) {
    own.with[parts.lines[i]] = parts.lines[i];
    for (const SongLine& line : picture_.lanes())
      if (line.take == parts.takes[i].id) own.with[line.line] = parts.lines[i];
  }
  const std::string lost = fitHearing(own);
  playItem(std::move(parts));
  played_.with = std::move(own.with);
  played_.chosen = true;
  if (!lost.empty()) sayNotAlone(lost);
}

void LiveComponent::playItem(TakePlayer::Item song) {
  song.hearing = hearing();  // what was heard last can have been another song
  song.startAt = std::exchange(startAt_, 0.0);
  played_ = {song.id, {}, {song.lines.begin(), song.lines.end()}, {}};
  player_.play(std::move(song));
}

void LiveComponent::playOther(TakePlayer::Item item) {
  played_ = {};
  startAt_ = 0;
  player_.play(std::move(item));
}

bool LiveComponent::isSong(const TakePlayer::State& state) const {
  return state.asked && !state.id.empty() && state.id == played_.id && isShown(state.song);
}

// --- the lines ---

TakePlayer::Hearing LiveComponent::hearing() const {
  const auto found = std::find_if(hearings_.begin(), hearings_.end(), [this](const auto& each) { return isShown(each.first); });
  return found == hearings_.end() ? TakePlayer::Hearing() : found->second;
}

void LiveComponent::keepHearing(TakePlayer::Hearing hearing) {
  std::erase_if(hearings_, [this](const auto& each) { return isShown(each.first); });
  if (!hearing.isAll()) hearings_.emplace_back(song_->keys, std::move(hearing));
}

void LiveComponent::setHearing(TakePlayer::Hearing hearing) {
  if (song_ == nullptr) return;
  keepHearing(hearing);
  // Another song that still plays has lines of its own.
  if (const TakePlayer::State state = player_.state(); state.id.empty()) {
    player_.hear(hearing);
  } else if (isShown(state.song)) {
    player_.hear(hearing);
    if (isSong(state) && !played_.chosen) {
      // One that has been recorded since it began is not in it: it goes on with that.
      const std::map<std::string, std::string> with = voicesOf(played_.mix).with;
      const auto isNew = [&](const std::string& line) {
        const auto found = with.find(line);
        return found != with.end() && played_.lines.count(found->second) == 0;
      };
      if (std::any_of(hearing.muted.begin(), hearing.muted.end(), isNew) || std::any_of(hearing.soloed.begin(), hearing.soloed.end(), isNew)) {
        startAt_ = state.from + state.position;
        playSongOf(played_.mix, state.label);
      }
    } else if (state.asked && !hearing.isAll()) {
      askAboutSong({"single", speak("What plays now is a single recording. Mute and solo are for the song.", "O que toca agora é uma gravação só. Mudo e solo valem para a música."),
                    {{speak("Hear the song", "Ouvir a música"), [this] { hearSong(); }}, closing()}});
    }
  }
  showSong();
  showPlayback();
}

std::set<std::string> LiveComponent::heardWith(const std::string& line, const SongLines::Voices& voices) {
  std::set<std::string> out;
  if (const auto own = voices.with.find(line); own != voices.with.end())
    for (const auto& [each, with] : voices.with)
      if (with == own->second) out.insert(each);
  return out;
}

juce::String LiveComponent::nameWith(const SongLine& line, const SongLines::Voices& voices) const {
  if (heardWith(line.line, voices).size() < 2) return line.name;
  const live::Take* section = song_ != nullptr ? song_->findTake(line.take) : nullptr;
  return section != nullptr && !section->what.empty() ? toJuce(section->what) : line.name;
}

void LiveComponent::sayNotAlone(const std::string& line) {
  const SongLine* const meant = picture_.song().find(line);
  if (meant == nullptr) return;
  // The agent has taken it out of the song, so it is in no version of it.
  if (meant->data != nullptr && meant->data->mute) {
    askAboutSong({"alone", meant->name + speak(" is muted in the project, so it is not in the song now.", " está no mudo no projeto, então agora não faz parte da música."), {closing()}});
    return;
  }
  const juce::String text = meant->name + (voicesOf(std::nullopt).with.count(line) != 0 ? speak(" is not in what is heard here.", " não está no que se ouve aqui.")
                                           : meant->isHeard() ? speak(" has only some bars recorded so far: mute and solo do not work for it in the song yet.", " só tem alguns compassos gravados: mudo e solo ainda não valem para ele na música.")
                                           : newestMix() ? speak(" has no recording of its own yet: it is only heard within the mix.", " ainda não tem uma gravação só sua: por enquanto só dá para ouvir dentro da mixagem.")
                                                         : speak(" has no recording of its own yet.", " ainda não tem uma gravação só sua."));
  const live::HostSeen* host = wholeSongHost();
  if (host != nullptr && NowRenderer::canHaveTracks(*host, *snapshot_->projects.at(host->pid)))
    askAboutSong({"alone", text, {{speak("Render each instrument", "Renderizar cada instrumento"), [this] { listenToNow(); }}, closing()}});
  else
    askAboutSong({"alone", text, {closing()}});
}

void LiveComponent::toggle(std::set<std::string> TakePlayer::Hearing::*which, const std::string& line) {
  // Of a recording that is heard at this moment, while it is made; else of the song.
  const TakePlayer::State state = player_.state();
  const auto recorded = state.asked ? liveLines_.end() : liveLines_.find(state.id);
  std::set<std::string> with = recorded != liveLines_.end() && recorded->second.count(line) != 0 ? recorded->second : heardWith(line, voices());
  TakePlayer::Hearing next = hearing();
  std::set<std::string>& lines = next.*which;
  if (lines.erase(line) != 0) {
    for (const std::string& each : with) lines.erase(each);
  } else if (with.empty()) {
    sayNotAlone(line);
    return;
  } else {
    lines.merge(with);
  }
  setHearing(std::move(next));
}

void LiveComponent::mute(const std::string& line) { toggle(&TakePlayer::Hearing::muted, line); }

void LiveComponent::hearAlone(const std::string& line) { toggle(&TakePlayer::Hearing::soloed, line); }

void LiveComponent::hearAll() { setHearing({}); }

juce::String LiveComponent::heardNow() const {
  if (song_ == nullptr) return {};
  const TakePlayer::Hearing hears = hearing();
  const SongLines::Voices own = voices();
  const auto names = [&](const std::set<std::string>& lines) {
    juce::StringArray out;
    for (const SongLine& line : picture_.lanes())
      if (lines.count(line.line) != 0) out.addIfNotAlreadyThere(nameWith(line, own));
    const int all = out.size();
    if (all > static_cast<int>(kNamedLines)) return juce::String(all) + speak(" instruments", " instrumentos");
    return out.joinIntoString(speak(" and ", " e "));
  };
  if (!hears.soloed.empty()) return speak("only ", "só ") + names(hears.soloed);
  if (!hears.muted.empty()) return speak("without ", "sem ") + names(hears.muted);
  if (const TakePlayer::State state = player_.state(); isSong(state)) return state.label;
  if (const auto mix = newestMix()) return nameOf(*mix);
  const auto parts = own.lines.size();
  if (parts == 0) return speak("nothing recorded yet", "ainda sem gravação");
  return juce::String(static_cast<int>(parts)) + (parts == 1 ? speak(" part", " parte") : speak(" parts together", " partes juntas"));
}

void LiveComponent::listenToLine(const std::string& name) {
  if (song_ == nullptr) return;
  const SongLine* const line = picture_.song().find(name);
  if (line == nullptr) return;
  SongLines::Voices voice = picture_.song().voice(*song_, *line);
  if (voice.takes.empty()) return;
  TakePlayer::Item item = itemOf(std::move(voice.takes), nameWith(*line, picture_.song().voices(*song_)));
  item.tracks = std::move(voice.tracks);
  // A track of another song can be called the same.
  if (const TakePlayer::State state = player_.state(); state.id == item.id && isShown(state.song))
    player_.stop();
  else
    playOther(std::move(item));
}

void LiveComponent::listenFrom(double seconds) {
  if (isSong(player_.state())) {
    player_.seekSong(seconds);
    return;
  }
  startAt_ = seconds;
  hear({});
}

// --- while it is made ---

void LiveComponent::offerLive(const live::Doing& doing) {
  followed_[doing.take.id] = {doing, song_->keys};
  offered_ = doing.take;
  player_.offer(liveItem(doing));
}

TakePlayer::Item LiveComponent::liveItem(const live::Doing& doing) {
  TakePlayer::Item item = itemOf({doing.take}, speak("Live: ", "Ao vivo: ") + (doing.ofSong ? speak("the song", "a música") : toJuce(doing.what)));
  std::set<std::string> lines;  // of the song, that are being recorded
  if (!doing.ofSong) {
    const std::string name = files::lowerCase(doing.what);
    for (const SongLine& line : picture_.lanes())
      if (line.isHeardIn(doing.pid, doing.sounding) || line.line == name) lines.insert(line.line);
    if (lines.empty()) lines.insert(name);
  }
  if (!lines.empty()) {
    item.lines = {*lines.begin()};
    item.with[*lines.begin()] = lines;
    item.hearing = hearing();
  }
  if (settings_.withSong && !lines.empty()) {
    // The rest of the song; of these instruments only what is new.
    SongLines::Voices own = voicesOf(newestMix());
    TakePlayer::Hearing hears = hearing();
    for (std::size_t i = 0; i < own.takes.size(); ++i) {
      const std::set<std::string> with = heardWith(own.lines[i], own);
      if (std::any_of(with.begin(), with.end(), [&](const std::string& each) { return lines.count(each) != 0; })) continue;
      // What the song has as one by now is muted as one, as when the song itself is played.
      for (std::set<std::string>* chosen : {&hears.muted, &hears.soloed})
        if (std::any_of(with.begin(), with.end(), [&](const std::string& each) { return chosen->count(each) != 0; })) chosen->insert(with.begin(), with.end());
      item.with[own.lines[i]] = with;
      item.takes.push_back(std::move(own.takes[i]));
      item.lines.push_back(std::move(own.lines[i]));
    }
    item.tracks = std::move(own.tracks);
    item.label += speak(", with the song", ", com a música");
    // Not while the song plays as it was: the lamps are its own.
    if (hears != hearing() && !isSong(player_.state())) {
      item.hearing = hears;
      keepHearing(std::move(hears));
      showSong();
    }
  }
  if (liveLines_.size() > kLiveKnown) liveLines_.clear();
  liveLines_[item.id] = std::move(lines);
  return item;
}

void LiveComponent::hearNewRecordings() {
  // What a recording is of, and what plays with it, the projects say: those of a song that has
  // just been chosen are still being read.
  if (song_ == nullptr || !isShown(snapshot_->followed)) return;
  const bool wanted = settings_.sound && !(options_.quiet && options_.quiet());
  // One that is being made, from its first seconds on.
  const live::Doing* making = nullptr;
  for (const live::Doing& doing : song_->doing)
    if (!doing.take.id.empty() && followed_.count(doing.take.id) == 0 && (making == nullptr || doing.since > making->since)) making = &doing;
  const TakePlayer::State state = player_.state();
  const bool follows = wanted && (making != nullptr || (!state.asked && std::any_of(song_->doing.begin(), song_->doing.end(), [&](const live::Doing& doing) { return !state.id.empty() && doing.take.id == state.id; })));
  if (wanted && making != nullptr) offerLive(*making);

  const live::Take* newest = nullptr;
  for (const auto* all : {&song_->recordings, &song_->mixes})
    for (const live::Take& take : *all)
      if (!take.handed && take.at > heardUpTo_ && (newest == nullptr || take.at > newest->at)) newest = &take;
  if (newest == nullptr) return;
  heardUpTo_ = newest->at;
  // First there was only the agent's own file, now there is the copy of the same take; or it was
  // heard while it was made.
  const bool same = followed_.count(newest->id) != 0 || (newest->ours && !offered_.ours && !newest->source.empty() && newest->source == offered_.source && newest->at - offered_.at < kSameTakeMs);
  // What was made while the human was at another song is not played when they come to this one.
  const bool old = live::nowMs() - newest->at > kJustRecordedMs;
  // It would take the place of the one that is being made.
  if (follows) return;
  if (same) offered_ = *newest;
  if (same || old || !wanted) return;
  offered_ = *newest;
  player_.offer(itemOf({*newest}, speak("Recording: ", "Gravação: ") + nameOf(*newest)));
}

void LiveComponent::setRecordingsHeard(bool heard) {
  // Silence first, whatever becomes of the rest.
  settings_.sound = heard;
  live_.setOn(heard);
  if (!heard) player_.stopOffered();
  changeSettings([heard](live::Settings& settings) { settings.sound = heard; });
  if (!heard || song_ == nullptr) return;
  // What is being made, or the last one, right away: that is what they want to hear.
  followed_.clear();
  if (live::nowMs() - heardUpTo_ < kJustRecordedMs) {
    heardUpTo_ = std::min(heardUpTo_, live::nowMs() - kJustRecordedMs);
    offered_ = {};
  }
  hearNewRecordings();
}

void LiveComponent::setWithSong(bool with) {
  settings_.withSong = with;
  withSong_.setOn(with);
  changeSettings([with](live::Settings& settings) { settings.withSong = with; });
  // What plays goes on that way, also when it is finished: that takes less time than hearing it.
  // And what waits begins that way.
  for (const std::string& id : std::set<std::string>{player_.state().id, offered_.id}) {
    const auto followed = followed_.find(id);
    if (followed == followed_.end() || !isShown(followed->second.song)) continue;
    // One that was given up is heard as long as nobody opens it anew.
    std::error_code ec;
    const std::filesystem::path& file = followed->second.doing.take.file;
    if (std::filesystem::exists(file, ec) || std::filesystem::exists(std::filesystem::path(file).replace_extension(".wav"), ec)) player_.exchange(liveItem(followed->second.doing));
  }
}

const live::HostSeen* LiveComponent::wholeSongHost() const {
  if (song_ == nullptr) return nullptr;
  if (const live::HostSeen* main = picture_.song().main; main != nullptr && main->running && snapshot_->projects.count(main->pid) != 0) return main;
  for (const live::HostSeen& host : song_->hosts) {
    const auto found = snapshot_->projects.find(host.pid);
    if (!host.running || found == snapshot_->projects.end()) continue;
    if (!host.part.empty() && live::familyOf(host.part) != live::Family::Other) continue;  // a section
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
    hearSong();
}

void LiveComponent::hearSong() {
  startAt_ = 0;
  hear({});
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

void LiveComponent::hear(Wish wish) {
  // What there is to hear depends on the projects, and those of a song that has just been
  // chosen are still being read.
  if (song_ != nullptr && !isShown(snapshot_->followed)) {
    wish.at = live::nowMs();
    later_ = std::move(wish);
    return;
  }
  later_.reset();
  begin(wish);
}

void LiveComponent::begin(const Wish& wish) {
  juce::StringArray unknown;
  if (!wish.only.empty() || !wish.without.empty()) {
    std::set<std::string> lines;
    std::string inMix;  // only there
    const SongLines::Voices own = voicesOf(newestMix());
    for (const std::string& name : wish.only.empty() ? wish.without : wish.only) {
      const std::vector<const SongLine*> meant = picture_.song().called(name);
      if (meant.empty()) unknown.add(toJuce(name));
      for (const SongLine* line : meant) {
        std::set<std::string> with = heardWith(line->line, own);
        if (with.empty() && !wish.now)
          inMix = line->line;
        else
          lines.insert(line->line);  // the version of now can have what no recording has
        lines.merge(with);
      }
    }
    if (lines.empty()) {
      // Everything instead would be a surprise.
      if (!inMix.empty())
        sayNotAlone(inMix);
      else
        sayUnknown(unknown);
      return;
    }
    TakePlayer::Hearing hears;
    (wish.only.empty() ? hears.muted : hears.soloed) = std::move(lines);
    setHearing(std::move(hears));
  }
  wish.now ? renderNow() : playSong();
  if (!unknown.isEmpty()) sayUnknown(unknown);
}

void LiveComponent::sayUnknown(const juce::StringArray& names) {
  askAboutSong({"unknown", speak("This song has no instrument called ", "Esta música não tem nenhum instrumento chamado ") + names.joinIntoString(speak(" or ", " ou ")) + ".", {closing()}});
}

void LiveComponent::playSong() {
  if (song_ == nullptr) return;
  askNothing();
  const live::HostSeen* host = wholeSongHost();
  // The mix, which can be the version of now that was rendered here.
  const std::optional<live::Take> newest = newestMix();
  const bool mix = newest.has_value();
  const bool ours = mix && rendered_ && newest->id == rendered_->take.id;
  std::vector<live::Take> takes = mix ? std::vector{*newest} : song_->toListenTo();
  std::int64_t madeAt = 0;
  for (const live::Take& take : takes) madeAt = std::max(madeAt, take.at);
  const bool changed = ours && host != nullptr ? rendered_->pid != host->pid || rendered_->number != host->number || rendered_->revision != host->revision : song_->changedAt() > madeAt;
  if (host != nullptr && (!mix || changed) && !NowRenderer::usesPlugins(*snapshot_->projects.at(host->pid))) {
    startNow(*host);
    return;
  }
  // Put together of audio that is there: that needs neither a mix nor a host, and a few bars that
  // were tried out are not the song.
  const std::size_t lines = mix ? 0 : voicesOf(std::nullopt).takes.size();
  if (lines > 0 && song_->together().empty()) {
    playSongOf(std::nullopt, juce::String(static_cast<int>(lines)) + (lines == 1 ? speak(" instrument", " instrumento") : speak(" instruments together", " instrumentos juntos")));
    if (host != nullptr)
      askAboutSong({"newer", speak("There is no mix yet: this is without its effects.", "Ainda não há mixagem: aqui faltam os efeitos."),
           {{speak("Render the version of now", "Renderizar a versão de agora"), [this] { listenToNow(); }}, closing()}});
    return;
  }
  if (!takes.empty()) {
    juce::String label = nameOf(takes.front());
    if (takes.size() > 1)
      label = juce::String(static_cast<int>(takes.size())) + speak(" parts together", " partes juntas");
    else if (!mix)
      label = (takes.front().handed ? speak("Finished part: ", "Parte pronta: ") : speak("Last recording: ", "Última gravação: ")) + label;
    if (mix)
      playSongOf(newest, label);
    else if (lines == 0)
      playItem(itemOf(takes, label));
    else
      playSongOf(std::nullopt, label);
    // What is newer than what plays now, if there is any.
    const std::vector<live::Take> parts = mix ? song_->together() : std::vector<live::Take>();
    if (std::any_of(parts.begin(), parts.end(), [&](const live::Take& take) { return take.at > madeAt; }))
      askAboutSong({"newer", speak("There are newer recordings than this mix.", "Há gravações mais novas que esta mixagem."),
           {{speak("Hear the parts together", "Ouvir as partes juntas"),
             [this, parts] {
               askNothing();
               playParts(partsOf(parts));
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
  startAt_ = 0;
  if (const live::Take* take = song_->findTake(id)) {
    if (take->kind == live::Take::Kind::Mix && !song_->mixes.empty() && take->id == song_->mixes.front().id)
      playSongOf(*take, nameOf(*take));
    else
      playOther(itemOf({*take}, nameOf(*take)));
  }
}

void LiveComponent::listenToNow() { hear({true}); }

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
  playSongOf(rendered_->take, nameOf(rendered_->take));
  return true;
}

void LiveComponent::rendered(Rendered ready) {
  rendered_ = std::move(ready);
  const std::vector<std::string>& song = rendered_->keys;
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
           if (playRendered()) return;
           TakePlayer::Item item = itemOf({rendered_->take}, nameOf(rendered_->take));
           item.song = rendered_->keys;
           playOther(std::move(item));
         }},
        closing()}});
}

bool LiveComponent::lacksInstruments() const {
  // An earlier version of now has its own, but the next one will need them anew.
  const std::map<std::string, std::string> heard = voicesOf(std::nullopt).with;
  const auto& lines = picture_.lanes();
  return std::any_of(lines.begin(), lines.end(), [&](const SongLine& line) {
    return heard.count(line.line) == 0 && (line.data == nullptr || (!line.data->mute && !line.data->clips.empty()));
  });
}

void LiveComponent::startNow(const live::HostSeen& host) {
  if (renderer_.isAtWork()) {
    if (isShown(rendering_.keys)) return;  // the notice says how far it is
    askAboutSong({"busy", speak("One at a time: the version of now of ", "Uma de cada vez: a versão de agora de ") + otherTitle(rendering_.keys) + speak(" is being rendered.", " está sendo renderizada."),
                  {{speak("Cancel that one", "Cancelar aquela"),
                    [this] {
                      renderer_.cancel();
                      hear({true});
                    }},
                   closing()}});
    return;
  }
  // With each instrument by itself, unless there are recordings of them all.
  const Project& project = *snapshot_->projects.at(host.pid);
  const bool tracks = lacksInstruments() && NowRenderer::canHaveTracks(host, project);
  if (rendered_ && rendered_->pid == host.pid && rendered_->number == host.number && rendered_->revision == host.revision && (!tracks || !rendered_->tracks.empty()) && playRendered()) return;
  if (const juce::String problem = NowRenderer::memoryProblem(host, project); problem.isNotEmpty()) {
    askAboutSong({"memory", problem, {closing()}});
    return;
  }
  rendering_ = {{}, song_->keys, host.pid, host.revision, {}, host.directory, host.number};
  for (const Track& track : project.tracks) rendering_.names[track.id] = track.name;
  renderer_.start(host, speak("Version of now", "Versão de agora"), tracks);
  updateNotice();
}

void LiveComponent::showListenMenu() {
  if (song_ == nullptr) return;
  juce::PopupMenu menu;
  const auto play = [this](std::vector<live::Take> takes, const juce::String& label) { return [this, takes, label] { playOther(itemOf(takes, label)); }; };
  const auto fromTheStart = [this](std::function<void()> song) {
    return [this, song = std::move(song)] {
      startAt_ = 0;
      song();
    };
  };
  for (std::size_t i = 0; i < std::min(kMenuMixes, song_->mixes.size()); ++i) {
    const live::Take& mix = song_->mixes[i];
    // The instruments are those of the newest one.
    if (i == 0)
      menu.addItem(nameOf(mix), fromTheStart([this, mix] { playSongOf(mix, nameOf(mix)); }));
    else
      menu.addItem(nameOf(mix), play({mix}, nameOf(mix)));
  }
  if (const std::vector<live::Take> parts = song_->together(); parts.size() > 1) {
    const TakePlayer::Item item = partsOf(parts);
    menu.addItem(item.label, fromTheStart([this, item] { playParts(item); }));
  }
  if (!song_->recordings.empty()) {
    const live::Take& last = song_->recordings.front();
    const juce::String label = speak("Last recording: ", "Última gravação: ") + nameOf(last);
    menu.addItem(label, play({last}, label));
  }
  std::error_code ec;
  if (rendered_ && isShown(rendered_->keys) && std::filesystem::exists(rendered_->take.file, ec)) menu.addItem(nameOf(rendered_->take), fromTheStart([this] { playRendered(); }));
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
  if (which == "recording" && song_ != nullptr && !song_->recordings.empty()) {
    playOther(itemOf({song_->recordings.front()}, nameOf(song_->recordings.front())));
    return;
  }
  Wish wish{which == "now", live::valueOr(what, "only", std::vector<std::string>()), live::valueOr(what, "without", std::vector<std::string>())};
  if (wish.only.empty() && wish.without.empty()) setHearing({});
  startAt_ = 0;
  hear(std::move(wish));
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
  if (!options_.shortcut.empty() && !options_.opener.empty()) {
    const bool there = live::readShortcut(options_.shortcut).has_value();
    menu.addItem(speak("Icon on the desktop", "Ícone na área de trabalho"), true, there, [this, there] { setShortcut(!there); });
  }
  menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(more_));
}

void LiveComponent::setShortcut(bool there) {
  try {
    if (!there) {
      live::removeShortcut(options_.shortcut);
      if (pending_.key == "shortcut") askNothing();
      return;
    }
    live::writeShortcut(options_.shortcut, options_.opener);
    ask({"shortcut", speak("MaxDaw Live is on your desktop: a double-click opens this window at any time. To have it on the taskbar, right-click the icon and pin it.",
                           "O MaxDaw Live está na sua área de trabalho: dois cliques abrem esta janela quando você quiser. Para ter o botão na barra de tarefas, clique no ícone com o botão direito e fixe."),
         {closing()}});
  } catch (const CommandError&) {
    fail(there ? speak("The icon could not be put on the desktop.", "Não deu para pôr o ícone na área de trabalho.")
               : speak("The icon could not be taken from the desktop.", "Não deu para tirar o ícone da área de trabalho."));
  }
}

void LiveComponent::paint(juce::Graphics& g) {
  g.setGradientFill(juce::ColourGradient::vertical(look::night, 0.0f, look::deep, static_cast<float>(getHeight())));
  g.fillAll();
  // A light behind the song's name, of the colours of its waveform.
  g.setGradientFill(juce::ColourGradient(look::violet.withAlpha(0.13f), 60.0f, 0.0f, look::violet.withAlpha(0.0f), 460.0f, 130.0f, true));
  g.fillRect(getLocalBounds().removeFromTop(150));
  for (const auto& card : {songCard_, feedCard_, soundCard_})
    if (!card.isEmpty()) look::drawCard(g, card);
}

int LiveComponent::noticeWidth() const {
  const int width = getWidth() - 20;
  return width >= kTwoColumnsFrom ? std::clamp(width * 2 / 5, 340, 520) : width;
}

void LiveComponent::resized() {
  auto area = getLocalBounds().reduced(12);
  auto header = area.removeFromTop(46);
  auto buttons = header.removeFromTop(30);
  more_.setBounds(buttons.removeFromRight(82));
  buttons.removeFromRight(6);
  if (open_.isVisible()) {
    open_.setBounds(buttons.removeFromRight(142));
    buttons.removeFromRight(6);
  }
  const int titleWidth = std::min(buttons.getWidth() / 2, juce::GlyphArrangement::getStringWidthInt(title_.getFont(), title_.getText()) + 20);
  title_.setBounds(buttons.removeFromLeft(titleWidth));
  buttons.removeFromLeft(8);
  songs_.setBounds(buttons.withSizeKeepingCentre(buttons.getWidth(), ChipRow::heightOfRows(1)));
  state_.setBounds(header);
  area.removeFromTop(kGap);

  soundCard_ = area.removeFromBottom(48);
  area.removeFromBottom(kGap);
  auto bottom = soundCard_.reduced(kPad);
  const bool narrow = bottom.getWidth() < 860;
  listen_.setBounds(bottom.removeFromLeft(narrow ? 112 : 136));
  listenMenu_.setBounds(bottom.removeFromLeft(28).withTrimmedLeft(3));
  bottom.removeFromLeft(kGap);
  volume_.setBounds(bottom.removeFromRight(narrow ? 60 : 100));
  bottom.removeFromRight(4);
  withSong_.setBounds(bottom.removeFromRight(withSong_.widthNeeded()).reduced(0, 2));
  bottom.removeFromRight(6);
  live_.setBounds(bottom.removeFromRight(live_.widthNeeded()).reduced(0, 2));
  bottom.removeFromRight(6);
  // What is playing needs the room more than a button that does nothing.
  next_.setVisible((next_.isEnabled() && bottom.getWidth() >= 150) || bottom.getWidth() >= kNextFrom);
  if (next_.isVisible()) {
    next_.setBounds(bottom.removeFromRight(72));
    bottom.removeFromRight(kGap);
  }
  playBar_.setBounds(bottom);

  // Two columns, the song and the agent, when there is room.
  const bool columns = area.getWidth() >= kTwoColumnsFrom;
  auto talk = columns ? area.removeFromRight(noticeWidth()) : area;
  if (columns) area.removeFromRight(kGap);

  auto writing = talk.removeFromBottom(64);
  auto send = writing.removeFromRight(126);
  send_.setBounds(send.removeFromTop(30));
  stopAndSend_.setBounds(send.removeFromBottom(30));
  writing.removeFromRight(6);
  message_.setBounds(writing);
  // The line takes its room from the picture when there is one column, and the lanes must not
  // move under a mouse that is held down.
  const bool about = !columns && picture_.isDragging() ? about_.isVisible() : about_.getText().isNotEmpty();
  about_.setVisible(about);
  aboutClear_.setVisible(about);
  if (about) {
    auto line = talk.removeFromBottom(24);
    aboutClear_.setBounds(line.removeFromRight(24).reduced(1));
    about_.setBounds(line);
  }
  talk.removeFromBottom(kGap);
  if (notice_.isVisible()) {
    notice_.setBounds(talk.removeFromBottom(notice_.heightFor(talk.getWidth())));
    talk.removeFromBottom(kGap);
  }

  // When a lot happens in a small window, the song stays visible: the agent says less.
  const int needed = thought_.heightFor(talk.getWidth());
  if (columns) {
    thought_.setBounds(talk.removeFromTop(std::clamp(talk.getHeight() - kGap - kLeastFeed, thought_.leastHeight(), needed)));
    talk.removeFromTop(kGap);
    feedCard_ = talk;
  } else {
    const int song = 2 * kPad + SongStrip::kLeastHeight + kLeastPicture;
    thought_.setBounds(talk.removeFromTop(std::clamp(talk.getHeight() - 2 * kGap - kLeastFeed - song, std::min(thought_.leastHeight(), std::max(0, talk.getHeight() - kGap - song)), needed)));
    talk.removeFromTop(kGap);
    const int feed = std::clamp(std::max(kLeastFeed, talk.getHeight() / 4), 0, std::max(0, talk.getHeight() - kGap - song));
    feedCard_ = feed >= kLeastFeed ? talk.removeFromBottom(feed) : juce::Rectangle<int>();
    if (!feedCard_.isEmpty()) talk.removeFromBottom(kGap);
    area = talk;
  }
  feed_.setVisible(!feedCard_.isEmpty());
  feed_.setBounds(feedCard_.isEmpty() ? juce::Rectangle<int>() : feedCard_.reduced(kPad / 2, kPad / 2));

  songCard_ = area;
  auto song = area.reduced(kPad);
  const auto above = song.removeFromTop(std::clamp(song.getHeight() / 4, SongStrip::kLeastHeight, SongStrip::kHeight));
  song.removeFromTop(4);
  pictureView_.setBounds(song);
  const int lanes = picture_.heightNeeded();
  const bool scrolls = lanes > song.getHeight();
  picture_.setSize(song.getWidth() - (scrolls ? pictureView_.getScrollBarThickness() + 2 : 0), std::max(lanes, song.getHeight()));
  if (getLocalBounds() != sizeThen_) followedLane_.clear();
  sizeThen_ = getLocalBounds();
  strip_.setBounds(above);
  strip_.show(picture_.song(), picture_.scale(), shownMix(), heardNow());
  repaint();
}

}  // namespace maxdaw::ui
