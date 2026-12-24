#include "mikrobi/update/updater.hpp"

#include <algorithm>

namespace mikrobi::update {

using hal::Status;

const char *text(Refusal refusal) noexcept {
    constexpr const char *names[] = {
        "none",     "records_off", "records_failed", "unconfirmed",  "conversation", "power",
        "memory",   "server",      "manifest",       "incompatible", "changed",      "legacy",
        "transfer", "image",       "digest",         "flash"};
    return names[static_cast<unsigned>(refusal)];
}

Refusal obstacle(const Conditions &conditions) noexcept {
    if (conditions.talking) {
        return Refusal::conversation;
    }
    if (!conditions.external && (conditions.percent == Conditions::unmeasured ||
                                 conditions.percent < Conditions::least_percent)) {
        return Refusal::power;
    }
    return conditions.free_internal < Conditions::least_memory ? Refusal::memory : Refusal::none;
}

bool Updater::start(const Conditions &conditions) noexcept {
    if (step_ != Step::rest) {
        return false;
    }
    if (!ledger_.usable()) {
        refusal_ = ledger_.kept() ? Refusal::records_failed : Refusal::records_off;
    } else if (slots_.look(view_) != Status::ok || view_.own() != SlotState::valid) {
        refusal_ = Refusal::unconfirmed; // Its slot is the only way back.
    } else {
        refusal_ = obstacle(conditions);
    }
    if (refusal_ != Refusal::none) {
        return false;
    }
    used_ = done_ = 0;
    retry_s_ = 0;
    fetch_.open("/mikrobi/v1/release", {release_us, static_cast<std::uint32_t>(buffer_.size())});
    step_ = Step::asking;
    return true;
}

void Updater::poll(const Conditions &conditions) noexcept {
    if (!active()) {
        return;
    }
    if (step_ != Step::leaving) {
        if (const auto why = obstacle(conditions); why != Refusal::none) {
            leave(why);
        }
    }
    switch (step_) {
    case Step::asking:
        ask();
        break;
    case Step::fetching:
        load();
        break;
    case Step::comparing:
    case Step::checking:
        if (!fetch_.closed()) {
            fetch_.poll(nullptr, 0);
        } else if (step_ == Step::checking) {
            check();
        } else {
            compare();
        }
        break;
    case Step::leaving:
        fetch_.poll(nullptr, 0);
        if (fetch_.closed()) {
            step_ = Step::rest;
        }
        break;
    case Step::rest:
    case Step::due:
        break;
    }
}

unsigned Updater::progress() const noexcept {
    return step_ == Step::fetching ? static_cast<unsigned>(std::uint64_t{done_} * 100 / file_.size)
           : step_ == Step::checking || step_ == Step::due ? 100
                                                           : 0;
}

// Ends the run. A download under way costs nothing here.
void Updater::leave(Refusal refusal) noexcept {
    refusal_ = refusal;
    if (ledger_.journal.phase == Phase::downloading) {
        ledger_.journal.paused();
        static_cast<void>(ledger_.save());
    }
    slots_.abandon();
    fetch_.close();
    step_ = Step::leaving;
}

void Updater::spend(Refusal refusal) noexcept {
    ledger_.journal.failed();
    static_cast<void>(ledger_.save()); // If this fails, no update starts any more in this run.
    leave(refusal);
}

void Updater::ask() noexcept {
    const auto got = fetch_.poll(buffer_.data() + used_, buffer_.size() - used_);
    used_ += got.bytes;
    if (got.step == Fetch::Step::wait || got.step == Fetch::Step::data) {
        return;
    }
    const auto &reply = fetch_.reply();
    retry_s_ = reply.retry_s;
    fetch_.close();
    if (got.step == Fetch::Step::end && reply.code == 200 && reply.type == Fetch::Type::json) {
        consider();
        return;
    }
    if (got.step != Fetch::Step::end || reply.code != 204) {
        leave(Refusal::server);
        return;
    }
    const bool withdrawn = ledger_.journal.phase != Phase::idle;
    ledger_.journal.withdraw();
    leave(withdrawn && !ledger_.save() ? Refusal::records_failed : Refusal::none);
}

bool Updater::suitable(const wire::Manifest &manifest) const noexcept {
    return manifest.board == suits_.board && manifest.layout == suits_.layout &&
           manifest.bootloader == suits_.bootloader && manifest.app == suits_.app &&
           manifest.pack == suits_.pack && manifest.store == suits_.store &&
           manifest.size <= slots_.capacity();
}

void Updater::consider() noexcept {
    wire::Manifest manifest;
    if (!reader_.read({reinterpret_cast<const char *>(buffer_.data()), used_}, manifest)) {
        leave(Refusal::manifest);
        return;
    }
    auto &journal = ledger_.journal;
    file_ = {manifest.size, manifest.digest};
    id_ = {};
    manifest.id.copy(id_.data(), id_.size() - 1);
    if (!journal.open(manifest.selection)) {
        leave(Refusal::none); // Settled already, or older than what the owner chose last.
        return;
    }
    if (journal.changed(manifest.selection, file_)) {
        leave(Refusal::changed);
        return;
    }
    if (journal.phase != Phase::idle && journal.high != manifest.selection) {
        journal.withdraw();
    }
    const bool good = suitable(manifest);
    if (journal.phase == Phase::idle) {
        journal.offer(manifest.selection, file_, good);
        if (!ledger_.save()) {
            leave(Refusal::records_failed);
            return;
        }
    }
    if (!good) {
        leave(Refusal::incompatible);
        return;
    }
    hash_from_start(Step::comparing);
}

// Whether the running image is this file already.
void Updater::compare() noexcept {
    Digest digest{};
    const auto read = hash_slot(view_.running, digest);
    if (read == Read::more) {
        return;
    }
    if (read == Read::whole && digest == file_.digest) {
        ledger_.journal.conclude(Outcome::confirmed);
        leave(ledger_.save() ? Refusal::none : Refusal::records_failed);
    } else if (ledger_.journal.phase == Phase::verified) {
        hash_from_start(Step::checking); // It is there since before a restart or a talk.
    } else {
        prepare();
    }
}

void Updater::prepare() noexcept {
    const auto slot = view_.spare();
    if (slots_.read(slot, 0, buffer_.data(), ImageHead::bytes) != Status::ok) {
        leave(Refusal::flash);
        return;
    }
    if (read_head(buffer_.data()).kind == Kind::foreign && !may_lose_foreign_image(records_)) {
        leave(Refusal::legacy);
        return;
    }
    ledger_.journal.download(slot);
    if (!ledger_.save()) { // Before the first byte, so that a restart costs a try.
        leave(Refusal::records_failed);
        return;
    }
    if (slots_.begin() != Status::ok) {
        spend(Refusal::flash);
        return;
    }
    std::array<char, 96> path{};
    constexpr std::string_view prefix = "/mikrobi/v1/artifacts/";
    static_assert(prefix.size() + sizeof(id_) <= sizeof(path));
    const std::string_view id(id_.data());
    const auto size = prefix.copy(path.data(), prefix.size());
    fetch_.open({path.data(), size + id.copy(path.data() + size, id.size())},
                {artifact_us, file_.size});
    hash_from_start(Step::fetching);
}

void Updater::load() noexcept {
    const auto got = fetch_.poll(buffer_.data() + used_, chunk - used_);
    used_ += got.bytes;
    if (got.step == Fetch::Step::failed) {
        spend(Refusal::transfer);
        return;
    }
    if (got.step == Fetch::Step::wait) {
        return;
    }
    const auto &reply = fetch_.reply();
    if (reply.code != 200 || reply.type != Fetch::Type::binary || reply.length != file_.size) {
        retry_s_ = reply.retry_s;
        spend(Refusal::transfer);
        return;
    }
    const bool last = done_ + used_ == file_.size;
    if ((used_ == chunk || last) && used_ != 0 && !store_chunk()) {
        return;
    }
    if (last) {
        loaded();
    } else if (got.step == Fetch::Step::end) {
        spend(Refusal::transfer);
    }
}

bool Updater::store_chunk() noexcept {
    if (done_ == 0) {
        const auto head = used_ >= ImageHead::bytes ? read_head(buffer_.data()) : ImageHead{};
        if (head.kind != Kind::own) {
            spend(Refusal::image);
            return false;
        }
        app_ = head.app;
    }
    hash_.add(buffer_.data(), used_);
    if (slots_.write(buffer_.data(), used_) != Status::ok) {
        spend(Refusal::flash);
        return false;
    }
    done_ += static_cast<std::uint32_t>(used_);
    used_ = 0;
    return true;
}

void Updater::loaded() noexcept {
    fetch_.close();
    Digest digest{};
    if (!hash_.finish(digest) || digest != file_.digest) {
        spend(Refusal::digest);
        return;
    }
    if (slots_.finish() != Status::ok) {
        spend(Refusal::image);
        return;
    }
    hash_from_start(Step::checking);
}

// Reads the flash again, whole, and only then selects it.
void Updater::check() noexcept {
    Digest digest{};
    const auto read = hash_slot(ledger_.journal.slot, digest);
    if (read == Read::more) {
        return;
    }
    if (read == Read::failed || digest != file_.digest) {
        spend(Refusal::flash);
        return;
    }
    if (ledger_.journal.phase == Phase::downloading) {
        ledger_.journal.downloaded(app_);
        if (!ledger_.save()) {
            leave(Refusal::records_failed);
            return;
        }
    }
    select();
}

void Updater::select() noexcept {
    ledger_.journal.select();
    if (!ledger_.save()) {
        leave(Refusal::records_failed); // The old image stays selected.
        return;
    }
    if (slots_.select_other() != Status::ok) {
        ledger_.journal.conclude(Outcome::rolled_back); // R3: one request only.
        static_cast<void>(ledger_.save());
        leave(Refusal::flash);
        return;
    }
    step_ = Step::due;
}

void Updater::hash_from_start(Step next) noexcept {
    hash_.begin();
    done_ = 0;
    used_ = 0;
    step_ = next;
}

// One chunk per call. The hash is there with the last one.
Updater::Read Updater::hash_slot(std::uint8_t slot, Digest &digest) noexcept {
    const auto size = std::min<std::size_t>(chunk, file_.size - done_);
    if (slots_.read(slot, done_, buffer_.data(), size) != Status::ok) {
        return Read::failed;
    }
    hash_.add(buffer_.data(), size);
    done_ += static_cast<std::uint32_t>(size);
    if (done_ != file_.size) {
        return Read::more;
    }
    return hash_.finish(digest) ? Read::whole : Read::failed;
}

} // namespace mikrobi::update
