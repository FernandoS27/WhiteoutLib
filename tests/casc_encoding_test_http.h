// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// Shared helpers for casc_encoding_test: an in-memory HTTP handler and an
/// openOnline() wrapper that runs EncodingTable::openLazyOnline without a network.

#pragma once

#include "../src/whiteout/storages/casc/cdn/cdn_fetcher.h"
#include "../src/whiteout/storages/casc/codec/blte.h"
#include "../src/whiteout/storages/casc/tables/encoding.h"

#include <algorithm>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace whiteout;
using namespace whiteout::storages::casc;

/// Serves one in-memory archive for every range-GET, so openLazyOnline runs
/// without a network. Implements the public interfaces::HttpHandler contract.
class InMemoryHttpHandler : public interfaces::HttpHandler {
public:
    explicit InMemoryHttpHandler(std::vector<u8> archive) : m_archive(std::move(archive)) {}

    /// Start offset of every range request received, in order.
    std::vector<u64> rangeStarts;

    void getAsync(const std::string& /*url*/, interfaces::HttpCallback callback) override {
        interfaces::HttpResponse resp;
        resp.statusCode = 404;
        callback(std::move(resp));
    }

    void getRangeAsync(const std::string& /*url*/, u64 start, u64 end,
                       interfaces::HttpCallback callback) override {
        rangeStarts.push_back(start);
        interfaces::HttpResponse resp;
        if (start >= m_archive.size() || end < start) {
            resp.statusCode = 416;
        } else {
            u64 const last = std::min<u64>(end, m_archive.size() - 1);
            resp.statusCode = 206;
            resp.body.assign(m_archive.begin() + start, m_archive.begin() + last + 1);
        }
        callback(std::move(resp));
    }

private:
    std::vector<u8> m_archive;
};

EncodingTable openOnline(std::span<const u8> encodingBytes) {
    // fetcher must outlive the table; keep it alive for the process.
    static std::vector<std::unique_ptr<InMemoryHttpHandler>> handlers;
    static std::vector<std::unique_ptr<CdnFetcher>> fetchers;
    auto blte = blteEncode(encodingBytes);
    u32 const encodedSize = u32(blte.size());
    handlers.push_back(std::make_unique<InMemoryHttpHandler>(std::move(blte)));
    fetchers.push_back(std::make_unique<CdnFetcher>(
        handlers.back().get(), std::vector<CdnServer>{{"cdn.invalid", "tpr/test", ""}}, nullptr));
    return EncodingTable::openLazyOnline(fetchers.back().get(), "00112233445566778899aabbccddeeff",
                                         0, encodedSize);
}

} // namespace
