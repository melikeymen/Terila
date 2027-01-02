#include "network/connection.hpp"

#include "world/trf/persist_writer.hpp"

#include "protocol/disconnect.hpp"
#include "protocol/handshake.hpp"
#include "protocol/login.hpp"
#include "protocol/packet.hpp"
#include "protocol/packet_ids.hpp"
#include "protocol/play.hpp"
#include "protocol/primitives.hpp"
#include "protocol/status.hpp"

namespace terila::network {

    void Connection::start() {
        component_ids_ = terila::item::component_ids(data_.component_ids,
            &data_.enchantment_ids);

        // The command grammar is built once per connection: it carries the item and
        // component registries, and the tree sent on login is generated from it.
        registry_ = std::make_unique<commands::Registry>(data_, component_ids_);
        registry_->install_all();

        // A plugin's registered command is a literal in the tree and nothing more: the line
        // itself is handed to the plugins before the registry parses it, so this node exists
        // only to make the client list and complete the word while the player types.
        if (hub_) {
            for (const std::string& name : hub_->plugin_commands()) {
                registry_->root().literal(name);
            }
        }

        asio::error_code ec;
        // Nagle would hold every small packet back for the peer's delayed ack, which shows
        // up as ten millisecond stalls between writes and made a whole view distance crawl.
        socket_.set_option(asio::ip::tcp::no_delay(true), ec);
        if (ec) {
            LOG_DEBUG(Network, "cannot disable Nagle: {}", ec.message());
        }

        const auto remote = socket_.remote_endpoint(ec);
        if (!ec) {
            remote_ = remote.address().to_string() + ":" + std::to_string(remote.port());
        }
        do_read();
    }

    void Connection::send(const std::vector<std::uint8_t>& data) {
        if (closed_) {
            return;
        }
        // The queue needs its own copy, but a finished write leaves a buffer behind that
        // assign() can refill without an allocation.
        std::vector<std::uint8_t> buffer;
        if (!write_pool_.empty()) {
            buffer = std::move(write_pool_.back());
            write_pool_.pop_back();
            buffer.assign(data.begin(), data.end());
        }
        else {
            buffer = data;
        }
        if (encrypt_cipher_) {
            encrypt_cipher_->process(buffer);
        }
        write_queue_.push_back(std::move(buffer));
        if (!writing_) {
            do_write();
        }
    }

    void Connection::send(std::vector<std::uint8_t>&& data) {
        if (closed_) {
            return;
        }
        if (encrypt_cipher_) {
            encrypt_cipher_->process(data);
        }
        write_queue_.push_back(std::move(data));
        if (!writing_) {
            do_write();
        }
    }

    void Connection::tick_entities() {
        // A held-down survival dig counts down once per tick.
        tick_breaking();
        send_entity_updates(mobs_.mobs());
        send_drop_updates();
        send_experience_updates();
        send_boat_updates();
        tick_menu();
    }

    const char* Connection::state_name(State s) noexcept {
        switch (s) {
        case State::Handshake:     return "Handshake";
        case State::Status:        return "Status";
        case State::Login:         return "Login";
        case State::Configuration: return "Configuration";
        case State::Play:          return "Play";
        }
        return "Unknown";
    }

    void Connection::process_packets() {
        // One packet at a time, erased before the next is read: the login handler still
        // parses the buffer from its start instead of from a framed payload, so a window
        // offset cannot be handed to it.
        // One scratch result for the whole drain: its payload vector keeps its capacity
        // between packets, so the steady state does not allocate per packet.
        terila::protocol::PacketResult packet_scratch_{};
        while (!closed_ && !closing_) {
            if (!terila::protocol::read_packet_into(
                    read_accum_.data(), read_accum_.size(), packet_scratch_)) {
                return;
            }

            // The login handler reads the buffer itself while it runs, so the packet is
            // dropped only after it has been handled. A bad packet must not kill the whole
            // server: catch any exception from one handler and close the offending
            // connection instead of letting it propagate out of the io thread.
            try {
                handle_packet(packet_scratch_.id, packet_scratch_.payload);
            }
            catch (const std::exception& e) {
                LOG_ERROR(Network, "packet handler threw for {}: {}", remote_, e.what());
                close();
                return;
            }
            catch (...) {
                LOG_ERROR(Network, "packet handler threw an unknown exception for {}",
                    remote_);
                close();
                return;
            }
            read_accum_.erase(read_accum_.begin(),
                read_accum_.begin() + static_cast<std::ptrdiff_t>(packet_scratch_.consumed));
        }
    }

    void Connection::do_read() {
        auto self = shared_from_this();

        socket_.async_read_some(
            asio::buffer(read_buffer_),
            [self](const asio::error_code& error, std::size_t bytes) {
                self->handle_read(error, bytes);
            }
        );
    }

    void Connection::handle_read(const asio::error_code& error, std::size_t bytes_transferred) {
        // The goodbye is already queued: whatever the peer still sends is not acted on.
        if (closing_) {
            return;
        }

        if (error == asio::error::eof) {
            LOG_DEBUG(Network, "client disconnected (eof)");
            close();
            return;
        }

        if (error) {
            if (error == asio::error::connection_reset || error == asio::error::connection_aborted) {
                LOG_DEBUG(Network, "client disconnected ({})", error.message());
            }
            else {
                LOG_WARN(Network, "read failed: {} ({})", error.message(), error.value());
            }
            close();
            return;
        }

        if (bytes_transferred == 0) {
            LOG_ERROR(Network, "read 0 bytes without error — TCP invariant violated");
            close();
            return;
        }

        LOG_TRACE(Network, "read {} bytes, accum={}", bytes_transferred, read_accum_.size() + bytes_transferred);

        if (decrypt_cipher_) {
            decrypt_cipher_->process(read_buffer_.data(), bytes_transferred);
        }

        read_accum_.insert(read_accum_.end(),
            read_buffer_.begin(),
            read_buffer_.begin() + bytes_transferred);

        if (read_accum_.size() > kMaxReadAccum) {
            LOG_ERROR(Network, "read buffer exceeded {} bytes, closing connection", kMaxReadAccum);
            close();
            return;
        }

        process_packets();

        do_read();
    }

    void Connection::handle_packet(std::int32_t id, const std::vector<std::uint8_t>& payload) {
        LOG_TRACE(Network, "packet id=0x{:02X} payload={} bytes in state {}",
            id, payload.size(), state_name(state_));

        // A plugin that watches this id sees the packet before the server acts on it, so an
        // observer and the handler always agree on the order they saw it in. A plugin that was
        // allowed to cancel it may answer that it be dropped, and then nothing handles it.
        if (hub_ != nullptr && state_ == State::Play) {
            if (hub_->packet_seen(id, payload.data(), payload.size())) {
                LOG_TRACE(Network, "packet id=0x{:02X} dropped by a plugin", id);
                return;
            }
        }

        switch (state_) {
        case State::Handshake:     handle_handshake(id, payload); break;
        case State::Status:        handle_status(id, payload); break;
        case State::Login:         handle_login(id, payload); break;
        case State::Configuration: handle_configuration(id, payload); break;
        case State::Play:          handle_play(id, payload); break;
        }
    }

    void Connection::kick(std::string_view reason) {
        LOG_INFO(Network, "{}[/{}] kicked: {}", username_, remote_, reason);
        disconnect_with(reason);
    }

    void Connection::shutdown(std::string_view reason) {
        if (closed_) {
            return;
        }
        kick(reason);
        close();
    }

    void Connection::disconnect_with(std::string_view reason) {
        if (closed_ || closing_) {
            return;
        }

        const auto& ids = terila::protocol::packet_ids();
        std::vector<std::uint8_t> out;
        bool queued = false;
        switch (state_) {
        case State::Login:
            queued = terila::protocol::write_login_disconnect(out, reason);
            break;
        case State::Configuration:
            queued = terila::protocol::write_component_disconnect(out, ids.config_disconnect, reason);
            break;
        case State::Play:
            queued = terila::protocol::write_component_disconnect(out, ids.play_disconnect, reason);
            break;
        case State::Handshake:
        case State::Status:
            // Neither state gives the client a packet to show a reason in.
            break;
        }

        LOG_INFO(Network, "{}[/{}] disconnected: {}",
            username_.empty() ? "unknown" : username_, remote_, reason);

        if (!queued) {
            close();
            return;
        }

        // The packet has to leave before the socket does, so close() runs from the write
        // that empties the queue instead of here.
        closing_ = true;
        asio::error_code ignored;
        keep_alive_timer_.cancel(ignored);
        login_timer_.cancel(ignored);
        hang_up_after_write_ = true;
        send(out);
        if (!writing_) {
            hang_up_after_write_ = false;
            close();
        }
    }

    void Connection::start_login_timeout() {
        auto self = shared_from_this();
        login_timer_.expires_after(std::chrono::seconds(30));
        login_timer_.async_wait([self](const asio::error_code& error) {
            if (error || self->closed_ || self->closing_) {
                return;
            }
            if (self->state_ == State::Play) {
                return;
            }
            LOG_WARN(Network, "login from {} did not finish in time, closing it", self->remote_);
            self->disconnect_with("Took too long to log in");
        });
    }

    void Connection::close() {
        if (closed_) {
            return;
        }
        closed_ = true;
        // Whatever is still queued for this player is never streamed, so the workers stop
        // before generating it.
        chunk_work_alive_->store(false, std::memory_order_relaxed);

        if (menu_open_) {
            close_menu();
        }

        // A build the cancel above stopped never queued its bytes, and this player is
        // leaving: his edited columns are written the slow way so a disconnect cannot drop
        // an edit the queue used to hold.
        if (!edit_builds_.empty()) {
            for (const auto& [key, build] : edit_builds_) {
                persist_chunk_edits(static_cast<std::int32_t>(key >> 32),
                    static_cast<std::int32_t>(key & 0xFFFFFFFFu));
            }
            edit_builds_.clear();
        }

        // Edits made since the last flush live only in this queue, so writing it here is
        // what stops a relog from restoring blocks the player had already broken. The writer
        // is drained for the same reason: the queue in front of it is not the disk.
        flush_pending_saves(pending_saves_.size());
        terila::world::trf::PersistWriter::shared().drain();

        // A player who disconnects steps out of his boat, so the hull keeps no ghost seat.
        if (riding_boat_ != 0 && boats_ != nullptr) {
            boats_->dismount(riding_boat_);
        }
        riding_boat_ = 0;

        // The file is what a relog reads, so it is written while these fields still hold
        // the state this session ended with.
        if (joined_) {
            save_player();
        }

        if (hub_ && joined_) {
            hub_->leave(entity_id_);
        }

        if (joined_) {
            LOG_INFO(Network, "{} left the game", username_);
        }
        else if (!username_.empty()) {
            LOG_DEBUG(Network, "{}[/{}] disconnected before joining the game", username_, remote_);
        }

        asio::error_code ignored;
        keep_alive_timer_.cancel(ignored);
        login_timer_.cancel(ignored);
        socket_.close(ignored);
    }

    void Connection::start_keep_alive() {
        auto self = shared_from_this();
        keep_alive_timer_.expires_after(std::chrono::seconds(15));
        keep_alive_timer_.async_wait([self](const asio::error_code& error) {
            if (error || self->closed_) {
                return;
            }

            std::vector<std::uint8_t> out;
            const std::int64_t id = self->next_keep_alive_id_++;
            if (terila::protocol::write_keep_alive(out, id)) {
                if (!self->keep_alive_answered_ && self->pending_keep_alive_id_ != 0) {
                    // Vanilla drops a client that misses a whole ping interval.
                    LOG_WARN(Network, "keep_alive id={} was never answered, closing the connection",
                        self->pending_keep_alive_id_);
                    self->close();
                    return;
                }
                self->pending_keep_alive_id_ = id;
                self->keep_alive_answered_ = false;
                self->send(out);
                LOG_DEBUG(Network, "keep_alive sent: id={}", id);
            }
            self->start_keep_alive();
        });
    }

    void Connection::do_write() {
        if (write_queue_.empty()) {
            writing_ = false;
            // The disconnect packet was the last thing queued, so this is where the socket
            // finally goes.
            if (hang_up_after_write_) {
                hang_up_after_write_ = false;
                close();
            }
            return;
        }
        writing_ = true;

        auto self = shared_from_this();

        // The socket takes the first few queued packets as one gathered write, so a burst of
        // small packets costs one call instead of one per packet. The buffers point into the
        // queue, which keeps its elements valid while it is appended to.
        std::vector<asio::const_buffer> buffers;
        std::size_t taken = 0;
        while (taken < write_queue_.size() && taken < kMaxWriteQueue) {
            const std::vector<std::uint8_t>& queued = write_queue_[taken];
            ++taken;
            if (!queued.empty()) {
                buffers.emplace_back(queued.data(), queued.size());
            }
        }
        if (buffers.empty()) {
            // Nothing but empty buffers: drop them and look at what follows.
            write_queue_.erase(write_queue_.begin(),
                write_queue_.begin() + static_cast<std::ptrdiff_t>(taken));
            writing_ = false;
            do_write();
            return;
        }

        // The count is captured as a value: moving the list into the handler would race the
        // argument that hands the same list to the write.
        const std::size_t buffer_count = buffers.size();
        asio::async_write(
            socket_,
            buffers,
            [self, taken, buffer_count](
                const asio::error_code& error, std::size_t bytes_transferred) {
                if (error) {
                    LOG_DEBUG(Network, "write failed: {} ({})", error.message(), error.value());
                    self->close();
                    return;
                }

                LOG_TRACE(Network, "wrote {} bytes in {} buffers", bytes_transferred, buffer_count);
                // The buffers are free once the write completes: keep a bounded few so the
                // next packets reuse their capacity instead of allocating again.
                for (std::size_t i = 0; i < taken && self->write_pool_.size() < kMaxWritePool; ++i) {
                    self->write_pool_.push_back(std::move(self->write_queue_[i]));
                }
                self->write_queue_.erase(self->write_queue_.begin(),
                    self->write_queue_.begin() + static_cast<std::ptrdiff_t>(taken));
                self->do_write();
                self->pump_chunks();
            }
        );
    }

} // namespace terila::network
