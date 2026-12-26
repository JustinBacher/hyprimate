#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <string_view>
#include <thread>

#include <wasmtime.h>

#include "shader/GlesWorkerAdvance.hpp"
#include "wasm/WindowWorker.hpp"
#include "window/PublicationReceipt.hpp"

using namespace hyprimate::wasm;
namespace animation = hyprimate::animation;
using namespace std::chrono_literals;
namespace {
    int failures = 0;
    void expect(bool value, const char *message) {
        if (!value) {
            std::cerr << "FAIL: " << message << '\n';
            ++failures;
        }
    }

    template <class Predicate>
    bool await(Predicate predicate) {
        const auto end = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < end) {
            if (predicate()) return true;
            std::this_thread::sleep_for(1ms);
        }
        return predicate();
    }

    std::shared_ptr<Module> module() {
        constexpr std::string_view wat = R"wat(
            (module
              (import "hyprimate_window_worker_v1" "job" (func $job (param i32) (result i32)))
              (import "hyprimate_window_worker_v1" "result" (func $result (param i32) (result i32)))
              (import "hyprimate_window_v1" "pose_result" (func $pose (param i32) (result i32)))
              (import "hyprimate_window_v1" "stage_output" (func $stage (param i32 i32 i32) (result i32)))
              (memory (export "memory") 1)
              (func (export "run") (result i32)
                (drop (call $job (i32.const 8)))
                (if (i64.eq (i64.load (i32.const 16)) (i64.const 8)) (then unreachable))
                ;; Serial 90 checks the original sample interval after a long idle.
                (if (i64.eq (i64.load (i32.const 16)) (i64.const 90))
                  (then (if (f64.ne (f64.load (i32.const 104)) (f64.const 1.25)) (then unreachable))))
                (if (i64.eq (i64.load (i32.const 16)) (i64.const 7))
                  (then (i32.store (i32.const 704) (i32.const 2)))
                  (else
                    (i32.store (i32.const 620) (i32.const 1072693248))
                    (i32.store (i32.const 628) (i32.const 1072693248))
                    (drop (call $pose (i32.const 600)))
                    (i32.store (i32.const 712) (i32.wrap_i64 (i64.load (i32.const 16))))
                    (drop (call $stage (i32.const 0) (i32.const 712) (i32.const 4)))
                    (i32.store (i32.const 704) (i32.const 1))))
                (drop (call $result (i32.const 704)))
                (i32.const 0)))
        )wat";
        wasm_byte_vec_t binary{};
        auto *error = wasmtime_wat2wasm(wat.data(), wat.size(), &binary);
        if (error) {
            wasmtime_error_delete(error);
            expect(false, "compile worker WAT");
            return {};
        }
        const auto result = std::make_shared<Module>();
        constexpr std::array<std::string_view, 1> exports{"run"};
        const auto prepared = result->prepare(std::as_bytes(std::span(binary.data, binary.size)),
            exports,
            ImportProfile::WindowWorkerV1);
        if (!prepared) std::cerr << "worker fixture: " << prepared.error() << '\n';
        wasm_byte_vec_delete(&binary);
        expect(prepared.has_value(), "prepare worker fixture");
        return prepared ? result : nullptr;
    }
    std::shared_ptr<Module> open_close_continuation_module() {
        constexpr std::string_view wat = R"wat(
            (module
              (import "hyprimate_window_worker_v1" "job" (func $job (param i32) (result i32)))
              (import "hyprimate_window_worker_v1" "result" (func $result (param i32) (result i32)))
              (import "hyprimate_window_worker_v3" "publication" (func $publication (param i32) (result i32)))
              (import "hyprimate_window_v1" "pose_result" (func $pose (param i32) (result i32)))
              (import "hyprimate_window_v1" "stage_output" (func $stage (param i32 i32 i32) (result i32)))
              (memory (export "memory") 1)
              (func (export "run") (result i32)
                (local $spin i64)
                (drop (call $job (i32.const 8)))
                (i64.store (i32.const 624) (i64.const 12345))
                (drop (call $publication (i32.const 600)))
                (if (i64.ne (i64.load (i32.const 624)) (i64.const 12345)) (then unreachable))
                (if (i32.eq (i32.load (i32.const 56)) (i32.const 0))
                  (then
                    (i32.store (i32.const 800)
                      (i32.add (i32.load (i32.const 800)) (i32.const 1)))
                    (if (i64.eq (i64.load (i32.const 16)) (i64.const 4))
                      (then (i32.store (i32.const 704) (i32.const 2)))
                      (else
                        (i32.store (i32.const 620) (i32.const 1072693248))
                        (i32.store (i32.const 628) (i32.const 1072693248))
                        (i32.store (i32.const 664) (i32.const 1065353216))
                        (drop (call $pose (i32.const 600)))
                        (i32.store (i32.const 712) (i32.const 1065353216))
                        (drop (call $stage (i32.const 0) (i32.const 712) (i32.const 4)))
                        (i32.store (i32.const 704) (i32.const 1))))
                    (drop (call $result (i32.const 704))))
                  (else
                    ;; Force Close itself to resume across fuel quanta.
                    (block $done
                      (loop $spin_loop
                        (br_if $done (i64.ge_u (local.get $spin) (i64.const 4000000)))
                        (local.set $spin (i64.add (local.get $spin) (i64.const 1)))
                        (br $spin_loop)))
                    (if (i32.ne (i32.load (i32.const 56)) (i32.const 1)) (then unreachable))
                    (if (i32.ne (i32.load (i32.const 604)) (i32.const 1)) (then unreachable))
                    (if (i64.eq (i64.load (i32.const 16)) (i64.const 7))
                      (then
                        (if (i64.ne (i64.load (i32.const 608)) (i64.const 2)) (then unreachable)))
                      (else
                        (if (i64.ne (i64.load (i32.const 608)) (i64.const 1)) (then unreachable))))
                    (if (i64.eq (i64.load (i32.const 16)) (i64.const 5))
                      (then
                        (if (i32.ne (i32.load (i32.const 800)) (i32.const 4)) (then unreachable)))
                      (else
                        (if (i64.eq (i64.load (i32.const 16)) (i64.const 7))
                          (then
                            (if (i32.ne (i32.load (i32.const 800)) (i32.const 2)) (then unreachable)))
                          (else
                            (if (i32.lt_u (i32.load (i32.const 800)) (i32.const 1)) (then unreachable))))))
                    (i32.store (i32.const 620) (i32.const 1072693248))
                    (i32.store (i32.const 628) (i32.const 1072693248))
                    (i32.store (i32.const 664) (i32.const 1065353216))
                    (drop (call $pose (i32.const 600)))
                    (i32.store (i32.const 712) (i32.const 1065353216))
                    (drop (call $stage (i32.const 0) (i32.const 712) (i32.const 4)))
                    (i32.store (i32.const 704) (i32.const 1))
                    (drop (call $result (i32.const 704)))))
                (i32.const 0)))
        )wat";
        wasm_byte_vec_t binary{};
        if (auto *error = wasmtime_wat2wasm(wat.data(), wat.size(), &binary)) {
            wasmtime_error_delete(error);
            expect(false, "compile Open-to-Close continuation WAT");
            return {};
        }
        const auto result = std::make_shared<Module>();
        constexpr std::array<std::string_view, 1> exports{"run"};
        const auto prepared = result->prepare(std::as_bytes(std::span(binary.data, binary.size)),
            exports,
            ImportProfile::WindowWorkerV3);
        wasm_byte_vec_delete(&binary);
        expect(prepared.has_value(), "prepare Open-to-Close continuation fixture");
        return prepared ? result : nullptr;
    }

    HyprimateWindowWorkerJobV1 job(std::uint64_t serial, bool begin = false) {
        HyprimateWindowWorkerJobV1 value{};
        value.op = begin ? HyprimateWindowWorkerBegin : HyprimateWindowWorkerAdvance;
        value.serial = serial;
        auto &obs = value.observation;
        obs.tick = serial;
        obs.event = HyprimateMove;
        obs.previous_event = HYPRIMATE_WINDOW_NO_PREVIOUS_EVENT;
        obs.phase = HyprimateWindowProject;
        obs.scale = 1;
        for (auto *box :
            {obs.body, obs.capture, obs.goal_body, obs.rest_capture, obs.screen, obs.work_area}) {
            box[2] = 100;
            box[3] = 100;
        }
        return value;
    }
    HyprimateWindowWorkerJobV1 open_job(std::uint64_t serial, bool begin = false) {
        auto value = job(serial, begin);
        value.observation.event = HyprimateOpen;
        value.observation.flags = HyprimateWindowOpenEnabled;
        return value;
    }
    constexpr std::array CAPACITIES{WorkerOutputSpec{WorkerOutputFormat::F32, 4, 0}};
    void continuation_sideband_exchange() {
        constexpr std::string_view wat = R"wat(
          (module
            (import "hyprimate_window_worker_v1" "job" (func $job (param i32) (result i32)))
            (import "hyprimate_window_worker_v1" "result" (func $result (param i32) (result i32)))
            (import "hyprimate_window_worker_v3" "publication" (func $publication (param i32) (result i32)))
            (import "hyprimate_window_v1" "pose_result" (func $pose (param i32) (result i32)))
            (import "hyprimate_window_v1" "stage_output" (func $stage (param i32 i32 i32) (result i32)))
            (import "hyprimate_continuation_v1" "stage_records" (func $records (param i32 i32 i32) (result i32)))
            (import "hyprimate_continuation_v1" "can_stage" (func $can_stage (param i32) (result i32)))
            (memory (export "memory") 1)
            (func (export "run") (result i32)
              (drop (call $job (i32.const 8)))
              (drop (call $publication (i32.const 800)))
              (i32.store (i32.const 900) (i32.const 42))
              (if (call $can_stage (i32.const 0))
                (then (drop (call $records (i32.const 0) (i32.const 900) (i32.const 1)))))
              (i32.store (i32.const 900) (i32.const 99))
              (i32.store (i32.const 620) (i32.const 1072693248))
              (i32.store (i32.const 628) (i32.const 1072693248))
              (drop (call $pose (i32.const 600)))
              (drop (call $stage (i32.const 0) (i32.const 900) (i32.const 4)))
              (i32.store (i32.const 704) (i32.const 1))
              (drop (call $result (i32.const 704)))
              (i32.const 0)))
        )wat";
        wasm_byte_vec_t binary{};
        if (auto *error = wasmtime_wat2wasm(wat.data(), wat.size(), &binary)) {
            wasmtime_error_delete(error);
            expect(false, "compile continuation worker");
            return;
        }
        const auto program = std::make_shared<Module>();
        constexpr std::array<std::string_view, 1> exports{"run"};
        const auto prepared = program->prepare(std::as_bytes(std::span(binary.data, binary.size)),
            exports,
            ImportProfile::WindowWorkerV3,
            true);
        wasm_byte_vec_delete(&binary);
        if (!prepared) {
            expect(false, "prepare continuation worker");
            return;
        }
        WindowWorkerPool pool(1);
        constexpr std::array specs{WorkerContinuationSpec{4, 4, 16}};
        auto lease = pool.admit(
            program, {}, CAPACITIES, FUEL_PER_TICK, 0, {}, false, 0, false, nullptr, specs);
        if (!lease) {
            expect(false, "admit continuation sidebands");
            return;
        }
        expect(lease->offer(job(1, true), true, {101, 1}) == WindowWorkerPool::Offer::Accepted,
            "offer continuation worker");
        if (!await([&] { return lease->sample_ready() || lease->failed(); }) || lease->failed()) {
            expect(false, "continuation worker publishes");
            return;
        }
        auto pin = lease->select(lease->sample_ready());
        expect(pin && pin.packet().source_token == 101,
            "legacy sideband retains its host source token");
        struct Exchange {
            std::vector<std::byte> spare = std::vector<std::byte>(16);
            animation::ReservedBlock saved;
        } exchange;
        const auto adopt = [](void *opaque,
                               std::uint16_t count,
                               animation::ReservedBlock &&input,
                               animation::ReservedBlock &recycled) noexcept {
            auto &exchange = *static_cast<Exchange *>(opaque);
            if (count != 1 || input.bytes().size() != 4 || input.bytes()[0] != std::byte{42} ||
                input.storage_size() != 16)
                return false;
            exchange.saved = std::move(input);
            recycled = animation::ReservedBlock(std::move(exchange.spare), 0);
            return true;
        };
        expect(bool(pin) && lease->exchange_continuation(pin, 0, adopt, &exchange),
            "worker transfers preallocated sideband and receives recycled storage");
        expect(bool(exchange.saved) && exchange.saved.bytes()[0] == std::byte{42},
            "guest mutation after staging cannot change adopted data");
        expect(!lease->exchange_continuation(pin, 0, adopt, &exchange),
            "sideband is transferred once");
        lease->cancel();
        expect(!lease->exchange_continuation(pin, 0, adopt, &exchange),
            "revoked pin cannot authorize adoption");

        WindowWorkerPool batch_pool(1);
        auto batch = batch_pool.admit(
            program, {}, CAPACITIES, FUEL_PER_TICK, 0, {}, false, 0, false, nullptr, specs);
        expect(bool(batch), "admit partial continuation batch");
        if (!batch) return;
        expect(
            batch->offer(job(1, true)) == WindowWorkerPool::Offer::Accepted, "partial batch begin");
        for (std::uint64_t serial = 2; serial <= 4; ++serial)
            expect(batch->offer(job(serial)) == WindowWorkerPool::Offer::Accepted,
                "fill output slots");
        if (!await([&] { return batch->sample_ready() >= 4 || batch->failed(); }) ||
            batch->failed()) {
            expect(false, "partial batch output slots fill");
            return;
        }
        std::array jobs{job(5), job(6), job(7)};
        for (auto &input : jobs) input.advance_s = .02;
        const auto partial = batch->offer_batch(jobs, {202, 1});
        expect(partial.result == WindowWorkerPool::Offer::AdvanceLimit && partial.accepted == 2,
            "source batch accepts a credit-limited prefix");
        const auto blocked = batch->offer_batch(std::span(jobs).subspan(2), {303, 1});
        expect(blocked.result == WindowWorkerPool::Offer::AdvanceLimit && blocked.accepted == 0,
            "zero accepted jobs do not consume a source");
        auto old = batch->select(batch->sample_ready());
        old = {};
        if (!await([&] { return batch->sample_ready() >= 5 || batch->failed(); }) ||
            batch->failed()) {
            expect(false, "partial continuation batch publishes");
            return;
        }
        const auto result = batch->select(batch->sample_ready());
        expect(result && result.serial() == 6 && result.packet().source_token == 202 &&
                   result.packet().continuations[0].records == 1,
            "only the final accepted job publishes its reserved source and records");
    }

    void continuation_publication_receipts() {
        constexpr std::string_view wat = R"wat(
          (module
            (import "hyprimate_window_worker_v1" "job" (func $job (param i32) (result i32)))
            (import "hyprimate_window_worker_v1" "result" (func $result (param i32) (result i32)))
            (import "hyprimate_window_worker_v3" "publication" (func $publication (param i32) (result i32)))
            (import "hyprimate_window_v1" "pose_result" (func $pose (param i32) (result i32)))
            (import "hyprimate_window_v1" "stage_output" (func $output (param i32 i32 i32) (result i32)))
            (import "hyprimate_continuation_v2" "stage_records" (func $records (param i32 i32 i32) (result i32)))
            (import "hyprimate_continuation_v2" "publication_result" (func $receipt (param i32 i32) (result i32)))
            (import "hyprimate_continuation_v3" "source_token" (func $source (param i32 i32) (result i32)))
            (import "hyprimate_continuation_v3" "stage_records" (func $reserved (param i32 i32 i32) (result i32)))
            (memory (export "memory") 1)
            (func (export "run") (result i32)
              (drop (call $job (i32.const 8)))
              (drop (call $publication (i32.const 800)))
              (if (i64.eq (i64.load (i32.const 16)) (i64.const 1))
                (then
                  (if (i32.ne (call $source (i32.const 0) (i32.const 936)) (i32.const 0))
                    (then unreachable))
                  (if (i64.ne (i64.load (i32.const 936)) (i64.const 101))
                    (then unreachable))
                  (i64.store (i32.const 944) (i64.const 16))
                  (i64.store (i32.const 952) (i64.const 102))
                  (i32.store (i32.const 960) (i32.const 55))
                  (if (i32.ne (call $reserved (i32.const 0) (i32.const 944) (i32.const 1)) (i32.const 1))
                    (then unreachable))
                  (i64.store (i32.const 904) (i64.const 17))
                  (i32.store (i32.const 912) (i32.const 42))
                  (if (i32.ne (call $records (i32.const 0) (i32.const 904) (i32.const 1)) (i32.const 0))
                    (then unreachable))))
              (if (i32.ne (call $receipt (i32.const 0) (i32.const 920)) (i32.const 0))
                (then unreachable))
              (i32.store (i32.const 620) (i32.const 1072693248))
              (i32.store (i32.const 628) (i32.const 1072693248))
              (drop (call $pose (i32.const 600)))
              (drop (call $output (i32.const 0) (i32.const 920) (i32.const 16)))
              (i32.store (i32.const 704) (i32.const 1))
              (drop (call $result (i32.const 704)))
              (i32.const 0)))
        )wat";
        wasm_byte_vec_t binary{};
        if (auto *error = wasmtime_wat2wasm(wat.data(), wat.size(), &binary)) {
            wasmtime_error_delete(error);
            expect(false, "compile receipt worker");
            return;
        }
        const auto program = std::make_shared<Module>();
        constexpr std::array<std::string_view, 1> exports{"run"};
        const auto prepared = program->prepare(std::as_bytes(std::span(binary.data, binary.size)),
            exports,
            ImportProfile::WindowWorkerV3,
            true);
        wasm_byte_vec_delete(&binary);
        if (!prepared) {
            expect(false, "prepare receipt worker");
            return;
        }
        WindowWorkerPool pool(1);
        constexpr std::array specs{WorkerContinuationSpec{4, 4, 16}};
        constexpr std::array outputSpecs{WorkerOutputSpec{WorkerOutputFormat::F32, 16, 0}};
        auto lease = pool.admit(
            program, {}, outputSpecs, FUEL_PER_TICK, 0, {}, false, 0, false, nullptr, specs);
        if (!lease) {
            expect(false, "admit receipt worker");
            return;
        }
        const auto receipt = lease->publication_receipt(0);
        expect(
            bool(receipt) && !lease->publication_receipt(1), "receipt cells are per declaration");
        expect(lease->offer(job(1, true), true, {101, 1}) == WindowWorkerPool::Offer::Accepted,
            "offer correlated packet");
        if (!await([&] { return lease->sample_ready() || lease->failed(); }) || lease->failed()) {
            expect(false, "correlated packet ready");
            return;
        }
        auto old = lease->select(lease->sample_ready());
        expect(old && old.packet().source_token == 101 &&
                   old.packet().continuations[0].correlation == 17,
            "packet retains host token and distinct guest correlation");
        expect(
            lease->offer(job(2)) == WindowWorkerPool::Offer::Accepted, "offer replacement packet");
        if (!await([&] { return lease->sample_ready() >= 2 || lease->failed(); }) ||
            lease->failed()) {
            expect(false, "replacement packet ready");
            return;
        }
        auto replacement = lease->select(lease->sample_ready());
        expect(receipt->snapshot().id == 0, "pinned superseded packet remains selectable");
        old = {};
        const auto rejected = receipt->snapshot();
        expect(rejected.id == 17 && rejected.result == animation::PublicationResult::Rejected,
            "releasing superseded packet rejects its publication");
        replacement = {};
        expect(lease->offer(job(3)) == WindowWorkerPool::Offer::Accepted, "offer receipt observer");
        if (!await([&] { return lease->sample_ready() >= 3 || lease->failed(); }) ||
            lease->failed()) {
            expect(false, "receipt observer ready");
            return;
        }
        const auto observed = lease->select(lease->sample_ready());
        std::uint64_t id{};
        std::uint32_t result{};
        if (observed && observed.output(0).size() == 16) {
            std::memcpy(&id, observed.output(0).data(), sizeof id);
            std::memcpy(&result, observed.output(0).data() + 8, sizeof result);
        }
        expect(id == 17 && result == 2, "guest observes durable rejection on a later invocation");
        expect(receipt->begin(18), "begin another publication");
        lease->cancel();
        const auto revoked = receipt->snapshot();
        expect(revoked.id == 18 && revoked.result == animation::PublicationResult::Revoked,
            "lease cancellation revokes pending publication with retained receipt");
        auto adopted = pool.admit(
            program, {}, outputSpecs, FUEL_PER_TICK, 0, {}, false, 0, false, nullptr, specs);
        if (!adopted) {
            expect(false, "admit adopted receipt worker");
            return;
        }
        expect(adopted->offer(job(1, true), true, {101, 1}) == WindowWorkerPool::Offer::Accepted,
            "offer adopted packet");
        if (!await([&] { return adopted->sample_ready() || adopted->failed(); }) ||
            adopted->failed()) {
            expect(false, "adopted packet ready");
            return;
        }
        auto pin = adopted->select(adopted->sample_ready());
        struct Adoption {
            std::shared_ptr<animation::PublicationReceipt> receipt;
            animation::ReservedBlock saved;
            std::vector<std::byte> spare = std::vector<std::byte>(16);
        } adoption{adopted->publication_receipt(0)};
        const auto adopt = [](void *opaque,
                               std::uint16_t,
                               animation::ReservedBlock &&block,
                               animation::ReservedBlock &recycled) noexcept {
            auto &state = *static_cast<Adoption *>(opaque);
            state.saved = std::move(block);
            recycled = animation::ReservedBlock(std::move(state.spare), 0);
            return true;
        };
        expect(pin && adopted->exchange_continuation(pin, 0, adopt, &adoption),
            "correlated sideband transfers to host without terminal acceptance");
        expect(adoption.receipt->snapshot().id == 0,
            "adoption alone does not acknowledge publication");
        expect(adoption.receipt->finish(17, animation::PublicationResult::Accepted),
            "host can report actual acceptance");
        pin = {};
        adopted->cancel();
        const auto accepted = adoption.receipt->snapshot();
        expect(accepted.id == 17 && accepted.result == animation::PublicationResult::Accepted,
            "later cancellation cannot overwrite terminal acceptance");
    }

    void reserved_continuation_stage() {
        constexpr std::string_view wat = R"wat(
          (module
            (import "hyprimate_window_worker_v1" "job" (func $job (param i32) (result i32)))
            (import "hyprimate_window_worker_v1" "result" (func $result (param i32) (result i32)))
            (import "hyprimate_window_worker_v3" "publication" (func $publication (param i32) (result i32)))
            (import "hyprimate_window_v1" "pose_result" (func $pose (param i32) (result i32)))
            (import "hyprimate_window_v1" "stage_output" (func $output (param i32 i32 i32) (result i32)))
            (import "hyprimate_continuation_v3" "source_token" (func $source (param i32 i32) (result i32)))
            (import "hyprimate_continuation_v3" "stage_records" (func $stage (param i32 i32 i32) (result i32)))
            (memory (export "memory") 1)
            (func (export "run") (result i32)
              (drop (call $job (i32.const 8)))
              (drop (call $publication (i32.const 800)))
              (drop (call $source (i32.const 1) (i32.const 904)))
              (if (i64.ne (i64.load (i32.const 904)) (i64.const 0)) (then unreachable))
              (i64.store (i32.const 912) (i64.const 21))
              (i64.store (i32.const 920) (i64.const 123))
              (i32.store (i32.const 928) (i32.const 42))
              (if (i32.ne (call $stage (i32.const 1) (i32.const 912) (i32.const 1)) (i32.const 1))
                (then unreachable))
              (drop (call $source (i32.const 0) (i32.const 904)))
              (if (i64.ne (i64.load (i32.const 904)) (i64.const 123)) (then unreachable))
              (if (i32.ne (call $stage (i32.const 0) (i32.const 912) (i32.const 1)) (i32.const 0))
                (then unreachable))
              (i32.store (i32.const 620) (i32.const 1072693248))
              (i32.store (i32.const 628) (i32.const 1072693248))
              (drop (call $pose (i32.const 600)))
              (drop (call $output (i32.const 0) (i32.const 928) (i32.const 4)))
              (i32.store (i32.const 704) (i32.const 1))
              (drop (call $result (i32.const 704)))
              (i32.const 0)))
        )wat";
        wasm_byte_vec_t binary{};
        if (auto *error = wasmtime_wat2wasm(wat.data(), wat.size(), &binary)) {
            wasmtime_error_delete(error);
            expect(false, "compile reserved continuation worker");
            return;
        }
        const auto program = std::make_shared<Module>();
        constexpr std::array<std::string_view, 1> exports{"run"};
        const auto prepared = program->prepare(std::as_bytes(std::span(binary.data, binary.size)),
            exports,
            ImportProfile::WindowWorkerV3,
            true);
        wasm_byte_vec_delete(&binary);
        if (!prepared) {
            expect(false, "prepare reserved continuation worker");
            return;
        }
        WindowWorkerPool pool(1);
        constexpr std::array specs{
            WorkerContinuationSpec{4, 4, 16}, WorkerContinuationSpec{4, 4, 16}};
        auto lease = pool.admit(
            program, {}, CAPACITIES, FUEL_PER_TICK, 0, {}, false, 0, false, nullptr, specs);
        if (!lease) {
            expect(false, "admit reserved continuation worker");
            return;
        }
        expect(lease->offer(job(1, true), true, {123, 1}) == WindowWorkerPool::Offer::Accepted,
            "offer reserved source");
        if (!await([&] { return lease->sample_ready() || lease->failed(); }) || lease->failed()) {
            expect(false, "reserved continuation worker publishes");
            return;
        }
        const auto pin = lease->select(lease->sample_ready());
        expect(pin && pin.packet().source_token == 123 &&
                   pin.packet().continuations[0].correlation == 21 &&
                   pin.packet().continuations[0].records == 1 &&
                   !pin.packet().continuations[1].records,
            "only the reserved declaration stages against the host source");
    }

    void typed_outputs_and_admission() {
        constexpr std::string_view wat = R"wat(
            (module
              (import "hyprimate_window_worker_v1" "job" (func $job (param i32) (result i32)))
              (import "hyprimate_window_worker_v1" "result" (func $result (param i32) (result i32)))
              (import "hyprimate_window_v1" "pose_result" (func $pose (param i32) (result i32)))
              (import "hyprimate_window_v1" "stage_output" (func $stage (param i32 i32 i32) (result i32)))
              (memory (export "memory") 1)
              (func (export "run") (result i32)
                (drop (call $job (i32.const 8)))
                (i32.store (i32.const 620) (i32.const 1072693248))
                (i32.store (i32.const 628) (i32.const 1072693248))
                (drop (call $pose (i32.const 600)))
                (i32.store (i32.const 800) (i32.const 65536))
                (i32.store (i32.const 804) (i32.const 2))
                (i32.store (i32.const 808) (i32.const 1065353216))
                (i32.store (i32.const 812) (i32.const 65536))
                (drop (call $stage (i32.const 1) (i32.const 808) (i32.const 4)))
                (drop (call $stage (i32.const 0) (i32.const 800) (i32.const 6)))
                (drop (call $stage (i32.const 2) (i32.const 812) (i32.const 4)))
                (if (i64.eq (i64.load (i32.const 16)) (i64.const 2))
                  (then (i32.store (i32.const 804) (i32.const 3))))
                (i32.store (i32.const 704) (i32.const 1))
                (drop (call $result (i32.const 704)))
                (i32.const 0)))
        )wat";
        wasm_byte_vec_t binary{};
        if (auto *error = wasmtime_wat2wasm(wat.data(), wat.size(), &binary)) {
            wasmtime_error_delete(error);
            expect(false, "compile typed worker WAT");
            return;
        }
        const auto program = std::make_shared<Module>();
        constexpr std::array<std::string_view, 1> exports{"run"};
        const auto prepared = program->prepare(std::as_bytes(std::span(binary.data, binary.size)),
            exports,
            ImportProfile::WindowWorkerV1);
        wasm_byte_vec_delete(&binary);
        expect(bool(prepared), "prepare typed worker");
        if (!prepared) return;
        WindowWorkerPool pool(1);
        constexpr auto cap = static_cast<std::uint32_t>(WORKER_MAX_PAYLOAD_BYTES);
        const std::array exact{WorkerOutputSpec{WorkerOutputFormat::F32, cap, 0}};
        const std::array over{WorkerOutputSpec{WorkerOutputFormat::F32, cap, 0},
            WorkerOutputSpec{WorkerOutputFormat::U16, 2, 1}};
        auto exact_run = pool.admit(program, {}, exact);
        expect(bool(exact_run), "pool accepts exact payload budget");
        if (exact_run) exact_run->cancel();
        expect(!pool.admit(program, {}, over), "pool rejects aggregate excess");
        constexpr std::uint32_t handoffSize = 16'384;
        const std::array tooLargeWithHandoff{
            WorkerOutputSpec{WorkerOutputFormat::F32, cap - handoffSize + 4, 0}};
        expect(
            !pool.admit(
                program, {}, tooLargeWithHandoff, FUEL_PER_TICK, handoffSize, {}, false, 0, true),
            "producer rejects output capacity plus handoff beyond packet budget");
        const std::array producerExact{
            WorkerOutputSpec{WorkerOutputFormat::F32, cap - handoffSize, 0}};
        auto producer =
            pool.admit(program, {}, producerExact, FUEL_PER_TICK, handoffSize, {}, false, 0, true);
        expect(bool(producer), "producer accepts output and handoff at exact packet budget");
        if (producer) producer->cancel();
        auto consumer = pool.admit(program, {}, tooLargeWithHandoff, FUEL_PER_TICK, handoffSize);
        if (!consumer) std::cerr << "consumer admission: " << consumer.error() << '\n';
        expect(bool(consumer), "consumer does not reserve handoff in output packet");
        if (consumer) consumer->cancel();
        const std::array malformed{WorkerOutputSpec{WorkerOutputFormat::U16, 3, 3}};
        expect(!pool.admit(program, {}, malformed), "pool rejects malformed typed spec");
        std::array specs{WorkerOutputSpec{WorkerOutputFormat::U16, 6, 3},
            WorkerOutputSpec{WorkerOutputFormat::F32, 4, 0},
            WorkerOutputSpec{WorkerOutputFormat::U32, 4, 65537}};
        auto run = pool.admit(program, {}, specs);
        if (!run) std::cerr << "typed specs admission: " << run.error() << '\n';
        expect(bool(run), "pool admits typed specs");
        if (!run) return;
        specs[0] = {WorkerOutputFormat::F32, 4, 0};  // admission owns the original
        expect(
            run->offer(job(1, true)) == WindowWorkerPool::Offer::Accepted, "typed begin offered");
        expect(await([&] { return run->sample_ready() || run->failed(); }), "typed begin finishes");
        expect(!run->failed(), "copied typed specs remain valid");
        const auto pin = run->select(run->sample_ready());
        expect(bool(pin) && pin.output(0).size() == 6 && pin.output(1).size() == 4 &&
                   pin.output(2).size() == 4,
            "typed mailbox exposes tightly packed ranges");
        if (pin) {
            expect(pin.packet().outputs[0].max_index == 2 &&
                       pin.packet().outputs[2].max_index == 65536,
                "typed mailbox preserves maxima");
            float value{};
            if (pin.output(1).size() == 4) std::memcpy(&value, pin.output(1).data(), 4);
            expect(value == 1.0F, "F32 after U16 is readable");
        }
        const auto frontier = run->sample_ready();
        expect(run->offer(job(2)) == WindowWorkerPool::Offer::Accepted,
            "invalid typed advance offered");
        expect(await([&] { return run->failed(); }), "bad final index faults lane");
        expect(run->sample_ready() == frontier, "bad output never advances ready frontier");
        expect(bool(pin) && pin.serial() == 1, "earlier pin survives rejected output");
        specs[0] = {WorkerOutputFormat::U16, 6, 3};
        auto bad_begin = pool.admit(program, {}, specs);
        expect(bool(bad_begin), "admit bad-first-output run");
        if (bad_begin) {
            expect(bad_begin->offer(job(2, true)) == WindowWorkerPool::Offer::Accepted,
                "bad-first-output begin offered");
            expect(await([&] { return bad_begin->failed(); }), "bad first output faults");
            expect(bad_begin->sample_ready() == 0 && !bad_begin->select(1),
                "bad first output publishes no Ready packet");
        }
    }

    void coherent_credit_and_frame_budget(const std::shared_ptr<Module> &program) {
        WindowWorkerPool pool(1);
        auto admitted = pool.admit(program, {}, CAPACITIES);
        expect(bool(admitted), "admit credit test run");
        if (!admitted) return;
        auto run = std::move(*admitted);
        expect(run.offer(job(1, true)) == WindowWorkerPool::Offer::Accepted, "credit test begin");
        for (std::uint64_t serial = 2; serial <= 4; ++serial)
            expect(
                run.offer(job(serial)) == WindowWorkerPool::Offer::Accepted, "fill packet slots");
        expect(await([&] { return run.sample_ready() >= 4 || run.failed(); }),
            "packet slots saturated");
        if (run.failed() || run.sample_ready() < 4) {
            expect(false, "credit test remains healthy");
            return;
        }
        const auto frame = [](std::uint64_t serial) {
            auto value = job(serial);
            value.advance_s = value.observation.sample_s = 1.0 / 60.0;
            return value;
        };
        for (std::uint64_t serial = 5; serial <= 7; ++serial)
            expect(run.offer(frame(serial)) == WindowWorkerPool::Offer::Accepted,
                "three nominal 60 Hz frames fit 50 ms");
        expect(run.offer(frame(8)) == WindowWorkerPool::Offer::AdvanceLimit,
            "fourth nominal 60 Hz frame exceeds 50 ms");
        for (std::uint64_t serial = 8; serial <= 36; ++serial)
            expect(run.offer(job(serial)) == WindowWorkerPool::Offer::Accepted, "fill input ring");
        expect(run.offer(job(37)) == WindowWorkerPool::Offer::Full,
            "full input ring rejects before retirement");

        const auto latest = run.select(run.sample_ready());
        expect(bool(latest) && latest.serial() == 4, "selection releases old packet slots");
        expect(await([&] { return run.sample_ready() >= 5 || run.failed(); }),
            "first charged frame published");
        expect(!run.failed(), "charged frame stays healthy");
        expect(run.offer(frame(37)) == WindowWorkerPool::Offer::Accepted,
            "visible result retires both queue occupancy and integration credit");
    }

    void original_sample_after_idle(const std::shared_ptr<Module> &program) {
        WindowWorkerPool pool(1);
        auto run = pool.admit(program, {}, CAPACITIES);
        expect(bool(run), "admit idle sample test run");
        if (!run) return;
        expect(run->offer(job(1, true)) == WindowWorkerPool::Offer::Accepted, "idle sample begin");
        expect(await([&] { return run->sample_ready() || run->failed(); }),
            "idle sample begin completes");
        auto advance = job(90);
        advance.advance_s = 0.01;
        advance.observation.sample_s = 1.25;
        expect(run->offer(advance) == WindowWorkerPool::Offer::Accepted,
            "long original sample is not integration backlog");
        expect(await([&] { return run->sample_ready() >= 2 || run->failed(); }),
            "long sample advance completes");
        expect(!run->failed(), "guest receives unchanged long original sample");
        const auto pin = run->select(run->sample_ready());
        expect(bool(pin) && pin.serial() == 90, "long sample produces its own pose");
    }

    void cutoff_pins_and_saturation(const std::shared_ptr<Module> &program) {
        WindowWorkerPool pool(1);
        auto admitted = pool.admit(program, {}, CAPACITIES);
        expect(admitted.has_value(), "admit first run");
        if (!admitted) return;
        auto run = std::move(*admitted);
        const auto before = run.sample_ready();
        expect(run.offer(job(1, true)) == WindowWorkerPool::Offer::Accepted, "offer begin");
        expect(await([&] { return run.sample_ready() >= 1 || run.failed(); }), "begin completes");
        expect(!run.failed(), "begin is healthy");
        expect(!run.select(before), "publication after cutoff is ineligible");
        auto first = run.select(run.sample_ready());
        expect(bool(first) && first.serial() == 1 && first.status() == WorkerStatus::Pose,
            "first pose selected");
        std::uint32_t first_word{};
        if (first && first.output(0).size() == sizeof(first_word))
            std::memcpy(&first_word, first.output(0).data(), sizeof first_word);
        expect(first_word == 1, "first payload copied from guest");
        auto reuse = run.select(run.sample_ready());
        expect(bool(reuse) && reuse.serial() == 1, "same packet reselected without invocation");
        reuse = {};
        const auto cutoff = run.sample_ready();
        expect(run.offer(job(2)) == WindowWorkerPool::Offer::Accepted,
            "queue first advance separately");
        expect(await([&] { return run.sample_ready() >= 2 || run.failed(); }),
            "first advance completes");
        auto old_cutoff = run.select(cutoff);
        expect(bool(old_cutoff) && old_cutoff.serial() == 1,
            "after-cutoff result cannot replace earlier pose");
        old_cutoff = {};
        const auto batchStart = std::chrono::steady_clock::now();
        for (std::uint64_t serial = 3; serial <= 4; ++serial)
            expect(run.offer(job(serial)) == WindowWorkerPool::Offer::Accepted,
                "queue ordered advance");
        expect(await([&] { return run.sample_ready() >= 4 || run.failed(); }),
            "all four packet slots filled");
        expect(std::chrono::steady_clock::now() - batchStart >= 2ms,
            "two quantum starts are spaced, with no banked burst");
        expect(!run.failed(), "saturation fixture healthy");
        auto charged = job(10);
        charged.advance_s = charged.observation.sample_s = 0.03;
        expect(run.offer(charged) == WindowWorkerPool::Offer::Accepted, "reserve advance backlog");
        charged = job(11);
        charged.advance_s = charged.observation.sample_s = 0.021;
        expect(run.offer(charged) == WindowWorkerPool::Offer::AdvanceLimit,
            "integration backlog exceeds 50 ms");
        for (std::uint64_t serial = 11; serial < 42; ++serial)
            expect(run.offer(job(serial)) == WindowWorkerPool::Offer::Accepted,
                "32 records fit without spill");
        expect(run.offer(job(42)) == WindowWorkerPool::Offer::Full, "33rd record backpressured");
        auto peer = pool.admit(program, {}, CAPACITIES);
        expect(bool(peer), "admit another run on saturated lane");
        if (peer) {
            expect(peer->offer(job(50, true)) == WindowWorkerPool::Offer::Accepted,
                "offer peer begin");
            expect(await([&] { return peer->sample_ready() || peer->failed(); }),
                "a full run does not starve another runnable run");
            expect(!peer->failed(), "peer run stays healthy");
        }
        auto latest = run.select(run.sample_ready());
        expect(bool(latest) && latest.serial() == 4, "select newest eligible pose");
        expect(await([&] { return run.sample_ready() >= 5 || run.failed(); }),
            "reclaimed slots wake worker");
        expect(!run.failed(), "queued input survives backpressure");
        latest = {};
        auto ordered = run.select(5);
        expect(bool(ordered) && ordered.serial() == 10,
            "first queued input survives saturation in FIFO order");
        expect(bool(first) && first.serial() == 1 && first_word == 1,
            "old pinned packet remains stable");
        run.cancel();
        expect(bool(first) && first.serial() == 1 && first.output(0).size() == 4,
            "pin remains valid after cancellation");
        ordered = {};
        first = {};
    }

    void retained_draws_allow_worker_progress(const std::shared_ptr<Module> &program) {
        WindowWorkerPool pool(1);
        auto admitted = pool.admit(program, {}, CAPACITIES);
        expect(bool(admitted), "admit retained draw progress test");
        if (!admitted) return;
        auto run = std::move(*admitted);
        expect(run.offer(job(1, true)) == WindowWorkerPool::Offer::Accepted,
            "offer first retained draw");
        expect(await([&] { return run.sample_ready() >= 1 || run.failed(); }),
            "first retained draw ready");
        auto accepted = run.select(run.sample_ready());
        expect(bool(accepted) && accepted.serial() == 1, "retain accepted predecessor");
        expect(run.offer(job(2)) == WindowWorkerPool::Offer::Accepted, "offer newer candidate");
        expect(await([&] { return run.sample_ready() >= 2 || run.failed(); }),
            "newer candidate ready");
        auto candidate = run.select(run.sample_ready());
        expect(bool(candidate) && candidate.serial() == 2, "retain newest drawn candidate");
        expect(run.offer(job(3)) == WindowWorkerPool::Offer::Accepted, "offer staged successor");
        expect(await([&] { return run.sample_ready() >= 3 || run.failed(); }),
            "staged successor ready");
        auto staged = run.select(run.sample_ready());
        expect(bool(staged) && staged.serial() == 3,
            "select staged successor with both draws retained");
        expect(run.offer(job(4)) == WindowWorkerPool::Offer::Accepted,
            "offer work while all three are held");
        expect(await([&] { return run.sample_ready() >= 4 || run.failed(); }),
            "remaining slot advances worker");
        expect(!run.failed(), "retained draws keep worker healthy");
        staged = {};
        candidate = {};
        auto next = run.select(run.sample_ready());
        expect(bool(next) && next.serial() == 4, "latest work remains selectable after releases");
        expect(bool(accepted) && accepted.serial() == 1, "accepted predecessor remains intact");
        accepted = {};
        next = {};
        expect(
            run.offer(job(5)) == WindowWorkerPool::Offer::Accepted, "offer after releasing draws");
        expect(await([&] { return run.sample_ready() >= 5 || run.failed(); }),
            "worker advances after release");
        const auto last = run.select(run.sample_ready());
        expect(bool(last) && last.serial() == 5 && !run.failed(),
            "released slots deliver healthy successor");
    }

    void batch_recycling_and_backpressure(const std::shared_ptr<Module> &program) {
        using Offer = WindowWorkerPool::Offer;
        WindowWorkerPool pool(1);
        auto run = pool.admit(program, {}, CAPACITIES);
        expect(bool(run), "admit batch ring test");
        if (!run) return;
        expect(run->offer(job(1, true)) == Offer::Accepted, "batch ring begin");
        for (std::uint64_t serial = 2; serial <= 4; ++serial)
            expect(run->offer(job(serial)) == Offer::Accepted, "saturate batch output slots");
        expect(await([&] { return run->sample_ready() >= 4 || run->failed(); }),
            "batch output slots saturated");
        if (run->failed() || run->sample_ready() < 4) return;

        std::array<HyprimateWindowWorkerJobV1, 35> jobs;
        for (std::size_t i = 0; i < jobs.size(); ++i) jobs[i] = job(10 + i);
        const auto partial = run->offer_batch(jobs);
        expect(partial.result == Offer::Full && partial.accepted == 32,
            "batch accepts exactly the available input prefix");
        const auto full = run->offer_batch(std::span(jobs).subspan(32));
        expect(full.result == Offer::Full && full.accepted == 0,
            "full ring rejects a batch without accepting anything");
        auto initial = run->select(run->sample_ready());
        expect(bool(initial) && initial.serial() == 4, "release slots for batched execution");
        initial = {};
        expect(await([&] { return run->sample_ready() >= 5 || run->failed(); }),
            "batch longer than output ring recycles intermediate packets");
        expect(!run->failed(), "batch recycling remains healthy");
        const auto final = run->select(run->sample_ready());
        expect(bool(final) && final.serial() == 41 && final.status() == WorkerStatus::Pose,
            "last accepted input publishes despite full rejection");
        std::uint32_t word{};
        if (final && final.output(0).size() == sizeof(word))
            std::memcpy(&word, final.output(0).data(), sizeof word);
        expect(word == 41 && run->sample_ready() == 5,
            "only the final batch packet and its payload are published");
        const auto remaining = run->offer_batch(std::span(jobs).subspan(32));
        expect(remaining.result == Offer::Accepted && remaining.accepted == 3,
            "rejected suffix can be offered after retirement");
        expect(await([&] { return run->sample_ready() >= 6 || run->failed(); }),
            "reoffered suffix produces a packet");
        const auto suffix = run->select(run->sample_ready());
        expect(bool(suffix) && suffix.serial() == 44, "suffix publishes its final input");
    }

    void batch_credit_and_validation(const std::shared_ptr<Module> &program) {
        using Offer = WindowWorkerPool::Offer;
        WindowWorkerPool pool(1);
        auto run = pool.admit(program, {}, CAPACITIES);
        expect(bool(run), "admit batch credit test");
        if (!run) return;
        expect(run->offer(job(1, true)) == Offer::Accepted, "batch credit begin");
        for (std::uint64_t serial = 2; serial <= 4; ++serial)
            expect(run->offer(job(serial)) == Offer::Accepted, "saturate credit output slots");
        expect(await([&] { return run->sample_ready() >= 4 || run->failed(); }),
            "batch credit output slots saturated");
        if (run->failed() || run->sample_ready() < 4) return;

        std::array jobs{job(10), job(11), job(12)};
        for (auto &input : jobs) input.advance_s = 0.02;
        const auto partial = run->offer_batch(jobs);
        expect(partial.result == Offer::AdvanceLimit && partial.accepted == 2,
            "batch credit rejects the first input beyond the 50 ms horizon");
        const auto blocked = run->offer_batch(std::span(jobs).subspan(2));
        expect(blocked.result == Offer::AdvanceLimit && blocked.accepted == 0,
            "exhausted credit accepts no further input");
        auto initial = run->select(run->sample_ready());
        expect(bool(initial), "release slots for credited batch");
        initial = {};
        expect(await([&] { return run->sample_ready() >= 5 || run->failed(); }),
            "credited prefix completes");
        const auto final = run->select(run->sample_ready());
        expect(
            bool(final) && final.serial() == 11, "credit-limited prefix publishes its last input");
        const auto retry = run->offer_batch(std::span(jobs).subspan(2));
        expect(retry.result == Offer::Accepted && retry.accepted == 1,
            "execution retires the batch's integration credit");
        expect(await([&] { return run->sample_ready() >= 6 || run->failed(); }),
            "retried credited input completes");

        std::array invalid{job(13), job(13), job(14)};
        const auto rejected = run->offer_batch(invalid);
        expect(rejected.result == Offer::Invalid && rejected.accepted == 1,
            "invalid serial stops the accepted prefix");
        expect(await([&] { return run->sample_ready() >= 7 || run->failed(); }),
            "valid prefix before invalid input completes");
        const auto valid = run->select(run->sample_ready());
        expect(bool(valid) && valid.serial() == 13, "valid prefix before invalid input publishes");
    }

    void batch_terminal_and_validation(const std::shared_ptr<Module> &program) {
        using Offer = WindowWorkerPool::Offer;
        WindowWorkerPool pool(1);
        auto run = pool.admit(program, {}, CAPACITIES);
        expect(bool(run), "admit batch terminal test");
        if (!run) return;
        std::array jobs{job(1, true), job(2), job(7), job(8)};
        const auto accepted = run->offer_batch(jobs);
        expect(accepted.result == Offer::Accepted && accepted.accepted == jobs.size(),
            "queue complete and trapping successor in one batch");
        expect(await([&] { return run->sample_ready() || run->failed(); }),
            "intermediate COMPLETE publishes");
        const auto terminal = run->select(run->sample_ready());
        expect(
            bool(terminal) && terminal.serial() == 7 && terminal.status() == WorkerStatus::Complete,
            "COMPLETE publishes even when it is not the batch's last input");
        expect(run->offer(job(9)) == Offer::Retired, "COMPLETE rejects subsequent offers");
        std::this_thread::sleep_for(25ms);
        expect(!run->failed() && run->sample_ready() == 1,
            "trapping successor is never executed after COMPLETE");

        auto fault = pool.admit(program, {}, CAPACITIES);
        expect(bool(fault), "admit intermediate validation test");
        if (!fault) return;
        std::array trapping{job(1, true), job(8), job(9)};
        const auto offered = fault->offer_batch(trapping);
        expect(offered.result == Offer::Accepted && offered.accepted == trapping.size(),
            "queue trapping intermediate input");
        expect(await([&] { return fault->failed(); }),
            "unpublished intermediate input is executed and validated");
        expect(!fault->sample_ready(), "trapping intermediate input publishes no packet");
    }

    void open_previews_publish_only_while_the_owner_is_clear() {
        const auto program = open_close_continuation_module();
        if (!program) return;
        WindowWorkerPool pool(1);
        const auto admit = [&] {
            return pool.admit(program, {}, CAPACITIES, FUEL_PER_TICK, 0, {}, true, 0);
        };
        // Serial 1 previews into a clear owner. Serials 2 and 3 run while it is
        // undrawn, publishing nothing and not blocking: COMPLETE (serial 4) is
        // reached without any acknowledgement.
        auto undrawn = admit();
        expect(bool(undrawn), "admit undrawn preview worker");
        if (undrawn) {
            const std::array queued{open_job(1, true), open_job(2), open_job(3), open_job(4)};
            const auto offered = undrawn->offer_batch(queued, {}, false, true);
            expect(offered.result == WindowWorkerPool::Offer::Accepted &&
                       offered.accepted == queued.size(),
                "queue unpublished Open batch with previews");
            expect(await([&] { return undrawn->failed() || undrawn->sample_ready() >= 2; }) &&
                       !undrawn->failed(),
                "previews do not block behind an undrawn pose");
            expect(undrawn->sample_ready() == 2, "only the first preview and COMPLETE publish");
            const auto last = undrawn->select(undrawn->sample_ready());
            expect(bool(last) && last.serial() == 4 && last.status() == WorkerStatus::Complete,
                "COMPLETE follows the unpublished previews");
            undrawn->cancel();
        }

        auto drawn = admit();
        expect(bool(drawn), "admit drawn preview worker");
        if (!drawn) return;
        const auto preview = [&](std::uint64_t serial, std::uint64_t sequence) {
            const std::array queued{open_job(serial, serial == 1)};
            expect(drawn->offer_batch(queued, {}, false, true).result ==
                       WindowWorkerPool::Offer::Accepted,
                "queue preview");
            expect(await([&] { return drawn->failed() || drawn->sample_ready() >= sequence; }) &&
                       !drawn->failed(),
                "preview publishes into a clear owner");
            const auto pose = drawn->select(drawn->sample_ready());
            expect(bool(pose) && pose.serial() == serial, "preview is the newest pose");
            if (pose) drawn->acknowledge(pose.serial());
        };
        preview(1, 1);
        preview(2, 2);
        drawn->cancel();
    }

    void open_readiness_checks_coalesced_poses() {
        constexpr std::string_view wat = R"wat(
            (module
              (import "hyprimate_window_worker_v1" "job" (func $job (param i32) (result i32)))
              (import "hyprimate_window_worker_v1" "result" (func $result (param i32) (result i32)))
              (import "hyprimate_window_v1" "pose_result" (func $pose (param i32) (result i32)))
              (import "hyprimate_window_v1" "stage_output" (func $stage (param i32 i32 i32) (result i32)))
              (memory (export "memory") 1)
              (func (export "run") (result i32)
                (drop (call $job (i32.const 8)))
                (i32.store (i32.const 620) (i32.const 1072693248))
                (i32.store (i32.const 628) (i32.const 1072693248))
                ;; 1 and 4: zero; 2 and 5: one; 3: one half.
                (f32.store (i32.const 664)
                  (if (result f32) (i64.eq (i64.load (i32.const 16)) (i64.const 3))
                    (then (f32.const 0.5))
                    (else (if (result f32)
                      (i32.or (i64.eq (i64.load (i32.const 16)) (i64.const 2))
                              (i64.eq (i64.load (i32.const 16)) (i64.const 5)))
                      (then (f32.const 1)) (else (f32.const 0))))))
                (drop (call $pose (i32.const 600)))
                (drop (call $stage (i32.const 0) (i32.const 712) (i32.const 4)))
                (i32.store (i32.const 704) (i32.const 1))
                (drop (call $result (i32.const 704)))
                (i32.const 0)))
        )wat";
        wasm_byte_vec_t binary{};
        if (auto *error = wasmtime_wat2wasm(wat.data(), wat.size(), &binary)) {
            wasmtime_error_delete(error);
            expect(false, "compile Open readiness WAT");
            return;
        }
        auto program = std::make_shared<Module>();
        constexpr std::array<std::string_view, 1> exports{"run"};
        const auto prepared = program->prepare(std::as_bytes(std::span(binary.data, binary.size)),
            exports,
            ImportProfile::WindowWorkerV1);
        wasm_byte_vec_delete(&binary);
        expect(bool(prepared), "prepare Open readiness fixture");
        if (!prepared) return;
        WindowWorkerPool pool(1);
        const auto exercise = [&](std::initializer_list<std::uint64_t> serials,
                                  bool open,
                                  bool faults) {
            auto run = pool.admit(program, {}, CAPACITIES);
            expect(bool(run), "admit readiness run");
            if (!run) return;
            std::array<HyprimateWindowWorkerJobV1, 5> inputs{};
            std::size_t count = 0;
            for (const auto serial : serials) {
                auto input = job(serial, count == 0);
                if (open) {
                    input.observation.event = HyprimateOpen;
                    input.observation.flags = HyprimateWindowOpenEnabled;
                }
                inputs[count++] = input;
            }
            const auto offered = run->offer_batch(std::span(inputs).first(count));
            expect(offered.result == WindowWorkerPool::Offer::Accepted && offered.accepted == count,
                "queue readiness batch");
            expect(await([&] { return run->failed() || run->sample_ready(); }),
                "readiness batch finishes");
            expect(run->failed() == faults, "Open readiness validation matches expectation");
            if (faults)
                expect(run->sample_ready() == 0,
                    "invalid intermediate cannot publish a later valid pose");
            else {
                const auto result = run->select(run->sample_ready());
                expect(bool(result) && result.serial() == inputs[count - 1].serial,
                    "valid readiness batch publishes its last pose");
            }
        };
        exercise({1, 2, 5}, true, false);
        exercise({1, 3, 5}, true, true);  // Nonbinary intermediate.
        exercise({1, 2, 4, 5}, true, true);  // Regression after an unpublished ready pose.
        exercise({1, 2, 3, 4, 5}, false, false);  // Move retains its existing progress contract.
    }
    void presentation_checkpoints() {
        constexpr std::string_view wat = R"wat(
          (module
            (import "hyprimate_window_worker_v1" "job" (func $job (param i32) (result i32)))
            (import "hyprimate_window_worker_v1" "result" (func $result (param i32) (result i32)))
            (import "hyprimate_window_worker_v3" "publication" (func $publication (param i32) (result i32)))
            (import "hyprimate_window_v1" "pose_result" (func $pose (param i32) (result i32)))
            (import "hyprimate_window_v1" "stage_output" (func $stage (param i32 i32 i32) (result i32)))
            (memory (export "memory") 1)
            (func (export "run") (result i32)
              (drop (call $job (i32.const 8)))
              (drop (call $publication (i32.const 800)))
              (if (i32.eq (i32.load (i32.const 804)) (i32.const 1))
                (then
                  (if (i64.ne (i64.load (i32.const 824)) (i64.const 1)) (then unreachable))
                  (if (i64.ne (i64.load (i32.const 840)) (i64.const 5)) (then unreachable))
                  (if (i32.eqz (i32.load (i32.add (i32.const 1000)
                          (i32.mul (i32.wrap_i64 (i64.load (i32.const 832))) (i32.const 4)))))
                    (then (return (i32.const -1)))))
                (else
                  (i32.store (i32.add (i32.const 1000)
                    (i32.mul (i32.wrap_i64 (i64.load (i32.const 16))) (i32.const 4))) (i32.const 1))))
              (i32.store (i32.const 620) (i32.const 1072693248))
              (i32.store (i32.const 628) (i32.const 1072693248))
              (i32.store (i32.const 664) (i32.const 1065353216))
              (drop (call $pose (i32.const 600)))
              (i32.store (i32.const 712) (i32.const 1065353216))
              (drop (call $stage (i32.const 0) (i32.const 712) (i32.const 4)))
              (i32.store (i32.const 704) (i32.const 1))
              (drop (call $result (i32.const 704)))
              (i32.const 0)))
        )wat";
        wasm_byte_vec_t binary{};
        if (auto *error = wasmtime_wat2wasm(wat.data(), wat.size(), &binary)) {
            wasmtime_error_delete(error);
            expect(false, "compile presentation checkpoint guest");
            return;
        }
        const auto program = std::make_shared<Module>();
        constexpr std::array<std::string_view, 1> exports{"run"};
        const auto prepared = program->prepare(std::as_bytes(std::span(binary.data, binary.size)),
            exports,
            ImportProfile::WindowWorkerV3);
        wasm_byte_vec_delete(&binary);
        if (!prepared) {
            expect(false, "prepare presentation checkpoint guest");
            return;
        }
        WindowWorkerPool pool(1);
        for (const std::uint64_t rollback : {1, 2}) {
            auto run = pool.admit(program, {}, CAPACITIES, FUEL_PER_TICK, 16, {}, true, 0, true);
            if (!run) {
                expect(false, "admit checkpoint worker");
                continue;
            }
            run->set_presentation_serials(0, 0, 0);
            expect(run->offer(open_job(1, true)) == WindowWorkerPool::Offer::Accepted,
                "offer checkpoint Open");
            if (!await([&] { return run->failed() || run->sample_ready(); }) || run->failed()) {
                expect(false, "checkpoint Open ready");
                continue;
            }
            auto pin = run->select(run->sample_ready());
            if (!pin) {
                expect(false, "select checkpoint Open");
                continue;
            }
            run->acknowledge(1);
            pin = {};
            run->set_presentation_serials(1, rollback, 5);
            auto close = job(3);
            close.observation.event = HyprimateClose;
            close.observation.previous_event = HyprimateOpen;
            close.observation.flags |= HyprimateWindowDying;
            run->suspend_for_close();
            if (!run->continue_close(close, {}, rollback)) {
                expect(false, "admit checkpoint Close");
                continue;
            }
            const bool done = await([&] {
                if (run->failed()) return true;
                const auto result = run->select(run->sample_ready());
                return result && result.serial() == 3;
            });
            expect(done && run->failed() == (rollback == 2),
                "retained rollback succeeds and missing rollback faults");
        }
    }
    void open_close_continuation_preserves_acknowledged_draw() {
        const auto program = open_close_continuation_module();
        if (!program) return;
        WindowWorkerPool pool(1);
        const auto admit = [&] {
            return pool.admit(program, {}, CAPACITIES, FUEL_PER_TICK, 0, {}, true, 0);
        };
        const auto acknowledgeFirst = [&](WindowWorkerPool::Lease &run) {
            expect(run.offer(open_job(1, true)) == WindowWorkerPool::Offer::Accepted,
                "Open BEGIN is accepted before Close continuation");
            expect(await([&] { return run.failed() || run.sample_ready(); }) && !run.failed(),
                "first Open owner pose is ready");
            const auto pin = run.select(run.sample_ready());
            expect(bool(pin) && pin.serial() == 1 && pin.status() == WorkerStatus::Pose,
                "first Open owner pose is selectable");
            if (pin) {
                run.acknowledge(pin.serial());
                run.acknowledge_scene(pin.serial());
            }
            return bool(pin);
        };
        const auto finishClose =
            [&](WindowWorkerPool::Lease &run, std::uint64_t serial, std::uint64_t last_drawn = 1) {
                auto close = job(serial);
                close.observation.event = HyprimateClose;
                close.observation.previous_event = HyprimateOpen;
                close.observation.flags |= HyprimateWindowDying;
                run.suspend_for_close();
                const bool continued = run.continue_close(close, {}, last_drawn);
                expect(continued, "Close continuation accepts the last acknowledged owner serial");
                if (!continued) return;
                const bool ready = await([&] {
                    if (run.failed()) return true;
                    const auto pin = run.select(run.sample_ready());
                    return pin && pin.serial() == serial;
                });
                expect(ready && !run.failed(),
                    "Close continuation produces a result from the retained Store");
                if (!ready || run.failed()) return;
                const auto pin = run.select(run.sample_ready());
                expect(bool(pin) && pin.serial() == serial && pin.status() == WorkerStatus::Pose,
                    "Close result advances past speculative Open results");
            };

        auto completed = admit();
        expect(bool(completed), "admit continuation Open worker");
        if (completed) {
            expect(acknowledgeFirst(*completed), "acknowledge first Open pose");
            const std::array queued{open_job(2), open_job(3), open_job(4)};
            const auto offered = completed->offer_batch(queued);
            expect(offered.result == WindowWorkerPool::Offer::Accepted &&
                       offered.accepted == queued.size(),
                "queue later Open poses and speculative COMPLETE");
            expect(await([&] { return completed->failed() || completed->sample_ready() > 1; }) &&
                       !completed->failed(),
                "speculative Open COMPLETE reaches the pool");
            auto terminal = completed->select(completed->sample_ready());
            expect(bool(terminal) && terminal.serial() == 4 &&
                       terminal.status() == WorkerStatus::Complete,
                "speculative Open COMPLETE is selectable but not owner-acknowledged");
            terminal = {};
            finishClose(*completed, 5);
        }

        auto racing = admit();
        expect(bool(racing), "admit racing continuation Open worker");
        if (racing) {
            expect(acknowledgeFirst(*racing), "acknowledge first pose before queued Open work");
            const std::array queued{open_job(2), open_job(3), open_job(4), open_job(5)};
            const auto offered = racing->offer_batch(queued);
            expect(offered.result == WindowWorkerPool::Offer::Accepted &&
                       offered.accepted == queued.size(),
                "queue Open work before suspension");
            finishClose(*racing, 6);
        }

        auto monotonic = admit();
        expect(bool(monotonic), "admit drawn-serial monotonicity worker");
        if (monotonic) {
            expect(monotonic->offer(open_job(1, true)) == WindowWorkerPool::Offer::Accepted,
                "offer first owner pose");
            expect(await([&] { return monotonic->failed() || monotonic->sample_ready(); }) &&
                       !monotonic->failed(),
                "first owner pose is published");
            auto older = monotonic->select(monotonic->sample_ready());
            expect(bool(older) && older.serial() == 1, "pin the older owner pose");
            if (older) monotonic->acknowledge(older.serial());
            expect(monotonic->offer(open_job(2)) == WindowWorkerPool::Offer::Accepted,
                "offer a newer owner pose");
            expect(await([&] { return monotonic->failed() || monotonic->sample_ready() > 1; }) &&
                       !monotonic->failed(),
                "newer owner pose is published");
            auto newer = monotonic->select(monotonic->sample_ready());
            expect(bool(newer) && newer.serial() == 2, "pin the newer owner pose");
            if (newer) {
                monotonic->acknowledge(newer.serial());
                monotonic->acknowledge_scene(newer.serial());
            }
            newer = {};
            auto stale = monotonic->select(1);
            expect(bool(stale) && stale.serial() == 1, "reselect older cutoff after newer draw");
            if (stale) monotonic->acknowledge(stale.serial());
            older = {};
            stale = {};
            finishClose(*monotonic, 7, 2);
        }
    }

    void close_after_active_status_load() {
        const auto program = open_close_continuation_module();
        if (!program) return;
        // 1 arms the lane, 2 holds it after the status load, 3 releases it.
        std::atomic<int> status_load_gate{};
        WindowWorkerPool pool(1,
            {
                .context = &status_load_gate,
                .after_status_load =
                    [](void *context) noexcept {
                        auto &gate = *static_cast<std::atomic<int> *>(context);
                        int armed = 1;
                        if (!gate.compare_exchange_strong(armed, 2, std::memory_order_acq_rel))
                            return;
                        gate.wait(2, std::memory_order_acquire);
                    },
            });
        auto run = pool.admit(program, {}, CAPACITIES, FUEL_PER_TICK, 0, {}, true);
        expect(bool(run), "admit deterministic continuation race worker");
        if (!run) return;
        expect(
            run->offer(open_job(1, true)) == WindowWorkerPool::Offer::Accepted, "offer race Open");
        if (!await([&] { return run->failed() || run->sample_ready(); }) || run->failed()) {
            expect(false, "race Open is ready");
            return;
        }
        auto pin = run->select(run->sample_ready());
        expect(bool(pin), "race Open pose selected");
        if (!pin) return;
        run->acknowledge(pin.serial());
        run->acknowledge_scene(pin.serial());
        pin = {};

        status_load_gate.store(1, std::memory_order_release);
        expect(run->offer(open_job(2)) == WindowWorkerPool::Offer::Accepted, "wake lane for race");
        const bool stopped =
            await([&] { return status_load_gate.load(std::memory_order_acquire) == 2; });
        expect(stopped, "lane paused immediately after Active status load");
        if (stopped) {
            auto close = job(6);
            close.observation.event = HyprimateClose;
            close.observation.previous_event = HyprimateOpen;
            close.observation.flags |= HyprimateWindowDying;
            run->suspend_for_close();
            expect(run->continue_close(close, {}, 1),
                "post Close while lane holds stale Active status");
        }
        status_load_gate.store(3, std::memory_order_release);
        status_load_gate.notify_all();
        if (!stopped) return;
        const auto deadline = std::chrono::steady_clock::now() + 200ms;
        bool ready = false;
        do {
            const auto selected = run->select(run->sample_ready());
            ready = selected && selected.serial() == 6;
            if (ready || run->failed()) break;
            std::this_thread::sleep_for(1ms);
        } while (std::chrono::steady_clock::now() < deadline);
        expect(
            ready && !run->failed(), "paused continuation runs Close before the progress timeout");
    }

    void close_and_stop_interrupt_start_spacing(const std::shared_ptr<Module> &peer_program) {
        const auto program = open_close_continuation_module();
        if (!program) return;
        using Clock = std::chrono::steady_clock;
        struct Probe {
            unsigned starts{};  // Written by the only lane, read after join.
            std::array<std::atomic<Clock::duration::rep>, 2> deadlines{};
        } probe;
        WindowWorkerPool pool(1,
            {
                .context = &probe,
                .before_invocation =
                    [](void *context) noexcept { ++static_cast<Probe *>(context)->starts; },
                .before_spacing_wait =
                    [](void *context, Clock::time_point deadline) noexcept {
                        auto &probe = *static_cast<Probe *>(context);
                        if (probe.starts && probe.starts <= probe.deadlines.size())
                            probe.deadlines[probe.starts - 1].store(
                                deadline.time_since_epoch().count(), std::memory_order_release);
                    },
                // Observe explicit lane wait points, not a race against the normal 2 ms gap.
                .start_spacing = 3s,
            });
        auto run = pool.admit(program, {}, CAPACITIES, FUEL_PER_TICK, 0, {}, true);
        auto peer = pool.admit(peer_program, {}, CAPACITIES);
        if (!run || !peer) {
            expect(false, "admit spacing test workers");
            return;
        }
        expect(run->offer(open_job(1, true)) == WindowWorkerPool::Offer::Accepted,
            "offer spacing Open");
        if (!await([&] { return run->sample_ready() || run->failed(); }) || run->failed()) {
            expect(false, "first spacing Open is ready");
            return;
        }
        auto pin = run->select(run->sample_ready());
        if (!pin) {
            expect(false, "select spacing Open");
            return;
        }
        run->acknowledge(pin.serial());
        run->acknowledge_scene(pin.serial());
        pin = {};

        const auto waitForDeadline = [&](std::size_t i) {
            (void)await([&] { return probe.deadlines[i].load(std::memory_order_acquire) != 0; });
            return Clock::time_point{
                Clock::duration{probe.deadlines[i].load(std::memory_order_acquire)}};
        };
        expect(peer->offer(job(10, true)) == WindowWorkerPool::Offer::Accepted,
            "queue ordinary peer work");
        const auto firstDeadline = waitForDeadline(0);
        if (firstDeadline == Clock::time_point{}) {
            expect(false, "ordinary peer is paced");
            return;
        }

        auto close = job(6);
        close.observation.event = HyprimateClose;
        close.observation.previous_event = HyprimateOpen;
        close.observation.flags |= HyprimateWindowDying;
        run->suspend_for_close();
        if (!run->continue_close(close, {}, 1)) {
            expect(false, "queue urgent Close");
            return;
        }
        const bool ready = await([&] {
            const auto selected = run->select(run->sample_ready());
            return (selected && selected.serial() == 6) || run->failed();
        });
        expect(ready && !run->failed() && !peer->sample_ready() && Clock::now() < firstDeadline,
            "urgent Close publishes ahead of the paced peer and before its deadline");

        const auto secondDeadline = waitForDeadline(1);
        if (secondDeadline == Clock::time_point{}) {
            expect(false, "peer remains paced after Close");
            return;
        }
        pool.stop();
        expect(Clock::now() < secondDeadline && probe.starts == 2 && !run->live() && !peer->live(),
            "stop interrupts the spacing wait, revokes both leases, and skips the queued "
            "invocation");
    }

    void terminal_and_fault(const std::shared_ptr<Module> &program) {
        WindowWorkerPool pool(1);
        auto complete = pool.admit(program, {}, CAPACITIES);
        expect(bool(complete), "admit complete run");
        if (!complete) return;
        expect(complete->offer(job(7, true)) == WindowWorkerPool::Offer::Accepted,
            "queue complete begin");
        expect(await([&] { return complete->sample_ready() || complete->failed(); }),
            "complete result ready");
        const auto pin = complete->select(complete->sample_ready());
        expect(bool(pin) && pin.status() == WorkerStatus::Complete && pin.serial() == 7,
            "COMPLETE is an ordered selectable packet");
        expect(complete->live() && !complete->failed(),
            "COMPLETE does not conflate lease authority with fault");
        expect(complete->offer(job(9)) == WindowWorkerPool::Offer::Retired,
            "complete stops further offers");
        complete->cancel();
        auto fault = pool.admit(program, {}, CAPACITIES);
        expect(bool(fault), "admit independent fault run");
        if (!fault) return;
        expect(fault->offer(job(8, true)) == WindowWorkerPool::Offer::Accepted,
            "queue trapping begin");
        expect(await([&] { return fault->failed(); }), "trap poisons instance");
        expect(!fault->select(fault->sample_ready()), "trap publishes no packet");
        for (std::uint64_t serial = 9; serial < 41; ++serial)
            expect(fault->offer(job(serial)) == WindowWorkerPool::Offer::Retired,
                "observed fault immediately closes every offer");
    }

    void limits_and_replacement(const std::shared_ptr<Module> &program) {
        WindowWorkerPool pool(4);
        std::array<WindowWorkerPool::Lease, 16> leases;
        for (auto &lease : leases) {
            auto admitted = pool.admit(program, {}, CAPACITIES);
            expect(bool(admitted), "reserve each of sixteen store and staging credits");
            if (admitted) lease = std::move(*admitted);
        }
        expect(!pool.admit(program, {}, CAPACITIES), "seventeenth admission rejected");
        const auto begin = job(1, true);
        expect(leases[0].offer(begin) == WindowWorkerPool::Offer::Accepted, "limits begin");
        auto advance = job(2);
        advance.advance_s = 0.051;
        expect(leases[0].offer(advance) == WindowWorkerPool::Offer::Invalid,
            "oversized quantum rejected");
        advance.advance_s = 0;
        advance.observation.sample_s = 0.051;
        expect(leases[0].offer(advance) == WindowWorkerPool::Offer::Accepted,
            "long measured sample accepted");
        expect(await([&] { return leases[0].sample_ready() || leases[0].failed(); }),
            "pinned run completes");
        auto pinned = leases[0].select(leases[0].sample_ready());
        expect(bool(pinned), "pin mailbox before cancellation");
        leases[0].cancel();
        expect(!pool.admit(program, {}, CAPACITIES), "outliving pin retains staging reservation");
        pinned = {};
        std::optional<WindowWorkerPool::Lease> replacement;
        expect(await([&] {
            auto next = pool.admit(program, {}, CAPACITIES);
            if (!next) return false;
            replacement.emplace(std::move(*next));
            return true;
        }),
            "cancelled lane releases credits for new run");
        if (replacement) {
            expect(replacement->offer(job(1, true)) == WindowWorkerPool::Offer::Accepted,
                "replacement gets fresh run");
            expect(await([&] { return replacement->sample_ready() || replacement->failed(); }),
                "replacement completes");
            const auto pin = replacement->select(replacement->sample_ready());
            expect(bool(pin) && pin.serial() == 1, "replacement cannot consume old output");
        }
    }

    void pinned_shutdown_retains_staging(const std::shared_ptr<Module> &program) {
        WindowWorkerPool::Pin pinned;
        {
            WindowWorkerPool old_pool(1);
            std::array<WindowWorkerPool::Lease, 16> leases;
            for (auto &lease : leases) {
                auto admitted = old_pool.admit(program, {}, CAPACITIES);
                expect(bool(admitted), "reserve old pool staging");
                if (admitted) lease = std::move(*admitted);
            }
            expect(leases[0].offer(job(1, true)) == WindowWorkerPool::Offer::Accepted,
                "old pool begin");
            expect(await([&] { return leases[0].sample_ready() || leases[0].failed(); }),
                "old pool pose ready");
            pinned = leases[0].select(leases[0].sample_ready());
            expect(leases[0].live(), "lease is authoritative before pool shutdown");
            expect(bool(pinned), "hold packet across pool shutdown");
            expect(leases[1].offer(job(2, true)) == WindowWorkerPool::Offer::Accepted,
                "queue another job before shutdown");
            old_pool.stop();
            expect(!leases[0].live(), "pool shutdown revokes retained lease authority");
            for (auto &lease : leases) lease.cancel();
        }
        std::uint32_t word{};
        if (pinned && pinned.output(0).size() == sizeof(word))
            std::memcpy(&word, pinned.output(0).data(), sizeof word);
        expect(word == 1, "pinned payload remains valid after pool destruction");

        WindowWorkerPool new_pool(1);
        std::array<WindowWorkerPool::Lease, 15> leases;
        for (auto &lease : leases) {
            auto admitted = new_pool.admit(program, {}, CAPACITIES);
            expect(bool(admitted), "reserve remaining staging after old shutdown");
            if (admitted) lease = std::move(*admitted);
        }
        auto blocked = new_pool.admit(program, {}, CAPACITIES);
        expect(!blocked && blocked.error() == "worker staging limit reached",
            "old pin prevents replacement after pool shutdown");
        pinned = {};
        auto replacement = new_pool.admit(program, {}, CAPACITIES);
        expect(bool(replacement), "replacement admitted after old storage is freed");
        if (replacement) {
            expect(replacement->offer(job(1, true)) == WindowWorkerPool::Offer::Accepted,
                "new pool replacement begins");
            expect(await([&] { return replacement->sample_ready() || replacement->failed(); }),
                "new pool replacement completes");
            const auto pin = replacement->select(replacement->sample_ready());
            expect(bool(pin) && pin.serial() == 1, "new pool replacement has its own output");
        }
    }

    // A guest whose quantum cost is set by the job serial: serial 4 spins about 4 million
    // iterations (more than the default 32M fuel, far below the 128M maximum), serial 99 never
    // ends.
    std::shared_ptr<Module> spin_module() {
        constexpr std::string_view wat = R"wat(
            (module
              (import "hyprimate_window_worker_v1" "job" (func $job (param i32) (result i32)))
              (import "hyprimate_window_worker_v1" "result" (func $result (param i32) (result i32)))
              (import "hyprimate_window_v1" "pose_result" (func $pose (param i32) (result i32)))
              (import "hyprimate_window_v1" "stage_output" (func $stage (param i32 i32 i32) (result i32)))
              (memory (export "memory") 1)
              (func (export "run") (result i32)
                (local $i i64) (local $n i64)
                (drop (call $job (i32.const 8)))
                (local.set $n (i64.mul (i64.load (i32.const 16)) (i64.const 1000000)))
                (if (i64.eq (i64.load (i32.const 16)) (i64.const 99))
                  (then (local.set $n (i64.const 9223372036854775807))))
                (block $done
                  (loop $spin
                    (br_if $done (i64.ge_u (local.get $i) (local.get $n)))
                    (local.set $i (i64.add (local.get $i) (i64.const 1)))
                    (br $spin)))
                (i32.store (i32.const 620) (i32.const 1072693248))
                (i32.store (i32.const 628) (i32.const 1072693248))
                (drop (call $pose (i32.const 600)))
                (i32.store (i32.const 712) (i32.wrap_i64 (i64.load (i32.const 16))))
                (drop (call $stage (i32.const 0) (i32.const 712) (i32.const 4)))
                (i32.store (i32.const 704) (i32.const 1))
                (drop (call $result (i32.const 704)))
                (i32.const 0)))
        )wat";
        wasm_byte_vec_t binary{};
        if (auto *error = wasmtime_wat2wasm(wat.data(), wat.size(), &binary)) {
            wasmtime_error_delete(error);
            expect(false, "compile spin WAT");
            return {};
        }
        const auto result = std::make_shared<Module>();
        constexpr std::array<std::string_view, 1> exports{"run"};
        const auto prepared = result->prepare(std::as_bytes(std::span(binary.data, binary.size)),
            exports,
            ImportProfile::WindowWorkerV1);
        wasm_byte_vec_delete(&binary);
        expect(prepared.has_value(), "prepare spin fixture");
        return prepared ? result : nullptr;
    }
    void elapsed_backlog_policy() {
        using hyprimate::shader::gles_detail::WorkerAdvanceBacklog;
        WorkerAdvanceBacklog backlog;
        expect(backlog.observe(0.04) == 0, "elapsed under cap is retained");
        const double dropped = backlog.observe(0.04);
        expect(dropped > 0.029 && dropped < 0.031 && backlog.seconds == 0.05,
            "excess elapsed is counted and bounded");
        backlog.accepted(0.025);
        expect(backlog.seconds > 0.024 && backlog.seconds < 0.026,
            "only accepted advance removes debt");
        expect(backlog.observe(0.01) == 0 && backlog.seconds > 0.034,
            "drained debt permits later catch-up");
        expect(!WorkerAdvanceBacklog::timed_out(20.0, 5.0) &&
                   WorkerAdvanceBacklog::timed_out(20.001, 5.0) &&
                   !WorkerAdvanceBacklog::timed_out(100.0, 0.0),
            "stretch ceiling is strict and requires a positive duration");
    }

    void two_lane_fairness() {
        const auto heavyProgram = spin_module();
        const auto lightProgram = module();
        if (!heavyProgram || !lightProgram) return;
        WindowWorkerPool pool(2);
        auto heavy = pool.admit(heavyProgram, {}, CAPACITIES, 4'000'000);
        auto light = pool.admit(lightProgram, {}, CAPACITIES);
        expect(bool(heavy) && bool(light), "admit heavy and light runs on two lanes");
        if (!heavy || !light) return;
        expect(heavy->offer(job(99, true)) == WindowWorkerPool::Offer::Accepted,
            "queue hostile heavy invocation");
        expect(light->offer(job(1, true)) == WindowWorkerPool::Offer::Accepted,
            "queue light invocation on second lane");
        expect(await([&] { return light->failed() || light->sample_ready(); }) && !light->failed(),
            "heavy lane cannot prevent light lane from publishing");
        const auto pin = light->select(light->sample_ready());
        expect(bool(pin) && pin.serial() == 1, "light lane publishes correct output");
        heavy->cancel();
        light->cancel();
    }

    void fuel_per_quantum() {
        const auto program = spin_module();
        if (!program) return;
        WindowWorkerPool pool(1);
        expect(!pool.admit(program, {}, CAPACITIES, 0), "zero fuel quantum is rejected");
        expect(!pool.admit(program, {}, CAPACITIES, MAX_WORKER_FUEL_PER_QUANTUM + 1),
            "a quantum above the host maximum is rejected");

        auto standard = pool.admit(program, {}, CAPACITIES, 4'000'000);
        expect(bool(standard), "admit with a small worker fuel quantum");
        if (!standard) return;
        expect(standard->offer(job(1, true)) == WindowWorkerPool::Offer::Accepted,
            "queue initial drawn pose");
        expect(await([&] { return standard->failed() || standard->sample_ready(); }) &&
                   !standard->failed(),
            "initial drawn pose is ready before expensive continuation");
        const auto drawnPin = standard->select(standard->sample_ready());
        expect(bool(drawnPin) && drawnPin.serial() == 1, "pin the last drawn checkpoint");
        expect(standard->offer(job(4)) == WindowWorkerPool::Offer::Accepted,
            "queue costly advancement");
        const auto peerProgram = module();
        auto same_lane_peer = pool.admit(peerProgram, {}, CAPACITIES);
        expect(bool(same_lane_peer), "admit a same-lane peer during pending worker fuel");
        if (same_lane_peer) {
            expect(same_lane_peer->offer(job(1, true)) == WindowWorkerPool::Offer::Accepted,
                "queue peer while expensive worker yields");
            expect(await([&] {
                return same_lane_peer->failed() || same_lane_peer->sample_ready();
            }) && !same_lane_peer->failed(),
                "same lane services peer between fuel quanta");
            // Intermediate serials may publish as quanta complete, at a rate that
            // varies with sanitizer timing; the invariant is that the peer was
            // serviced before the costly step completed and the drawn pin survives.
            expect(standard->sample_ready() < 4 && drawnPin.serial() == 1,
                "pending worker leaves the last drawn checkpoint selected");
            const auto peerPin = same_lane_peer->select(same_lane_peer->sample_ready());
            expect(bool(peerPin) && peerPin.serial() == 1,
                "same-lane peer publishes its completed result");
            same_lane_peer->cancel();
        }
        expect(await([&] { return standard->failed() || standard->sample_ready() > 1; }) &&
                   !standard->failed(),
            "worker continues across fuel quanta to finish a 40M-fuel step");
        const auto standardPin = standard->select(standard->sample_ready());
        expect(bool(standardPin) && standardPin.serial() == 4,
            "continued worker publishes only its completed result");
        standard->cancel();

        auto declared = pool.admit(program, {}, CAPACITIES, MAX_WORKER_FUEL_PER_QUANTUM);
        expect(bool(declared), "admit with the maximum declared quantum");
        if (!declared) return;
        expect(declared->offer(job(4, true)) == WindowWorkerPool::Offer::Accepted,
            "queue costly begin again");
        expect(await([&] { return declared->failed() || declared->sample_ready(); }) &&
                   !declared->failed(),
            "a declared quantum lets the same step finish");
        const auto pin = declared->select(declared->sample_ready());
        expect(bool(pin) && pin.serial() == 4, "the declared-quantum result is selectable");
        declared->cancel();

        // Hostile: a bounded async invocation faults at its wall deadline or
        // total fuel cap and retires only its own lease; a peer lane keeps producing.
        auto peer = pool.admit(program, {}, CAPACITIES);
        auto hostile = pool.admit(program, {}, CAPACITIES, MAX_WORKER_FUEL_PER_QUANTUM);
        expect(bool(peer) && bool(hostile), "admit peer and hostile runs");
        if (!peer || !hostile) return;
        const auto begin = std::chrono::steady_clock::now();
        expect(hostile->offer(job(99, true)) == WindowWorkerPool::Offer::Accepted,
            "queue endless begin");
        expect(peer->offer(job(1, true)) == WindowWorkerPool::Offer::Accepted, "queue peer begin");
        expect(await([&] { return hostile->failed(); }),
            "an endless guest traps at the declared maximum");
        const auto trapped = std::chrono::steady_clock::now() - begin;
        expect(await([&] { return peer->sample_ready() || peer->failed(); }) && !peer->failed(),
            "the peer lane is unaffected by the trapped run");
        const auto peerPin = peer->select(peer->sample_ready());
        expect(bool(peerPin) && peerPin.serial() == 1, "the peer's committed output is intact");
        expect(hostile->offer(job(100)) == WindowWorkerPool::Offer::Retired,
            "the trapped run accepts no more work");
        std::cout << "max-budget quantum trapped after "
                  << std::chrono::duration_cast<std::chrono::milliseconds>(trapped).count()
                  << " ms\n";
    }
}  // namespace

int main() {
    elapsed_backlog_policy();
    two_lane_fairness();
    typed_outputs_and_admission();
    open_readiness_checks_coalesced_poses();
    open_close_continuation_preserves_acknowledged_draw();
    open_previews_publish_only_while_the_owner_is_clear();
    presentation_checkpoints();
    close_after_active_status_load();
    fuel_per_quantum();
    continuation_sideband_exchange();
    continuation_publication_receipts();
    reserved_continuation_stage();
    const auto program = module();
    if (program) {
        close_and_stop_interrupt_start_spacing(program);
        coherent_credit_and_frame_budget(program);
        original_sample_after_idle(program);
        cutoff_pins_and_saturation(program);
        retained_draws_allow_worker_progress(program);
        batch_recycling_and_backpressure(program);
        batch_credit_and_validation(program);
        batch_terminal_and_validation(program);
        terminal_and_fault(program);
        limits_and_replacement(program);
        pinned_shutdown_retains_staging(program);
    }
    return failures ? 1 : 0;
}
