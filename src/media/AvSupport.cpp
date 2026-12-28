#include "media/AvSupport.h"

#include <Windows.h>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <utility>

extern "C" {
#include <libavcodec/version.h>
#include <libavfilter/avfilter.h>
#include <libavfilter/version.h>
#include <libavformat/version.h>
#include <libavutil/avutil.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>
#include <libavutil/version.h>
#include <libswresample/swresample.h>
#include <libswresample/version.h>
#include <libswscale/swscale.h>
#include <libswscale/version.h>
}

namespace montaz::media {
namespace {

std::atomic<std::shared_ptr<const InputOpenObserver>> inputObserver;

bool isSeparator(char character) noexcept
{
    return character == '/' || character == '\\';
}

bool isLocalPath(std::string_view path) noexcept
{
    if (path.empty() || path.find('\0') != std::string_view::npos
        || (path.size() >= 2 && isSeparator(path[0]) && isSeparator(path[1]))) {
        return false;
    }

    const auto colon = path.find(':');
    if (colon == std::string_view::npos) {
        return true;
    }

    const char first = path.front();
    const bool driveLetter = (first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z');
    return colon == 1 && driveLetter && path.size() >= 3 && isSeparator(path[2])
        && path.find(':', 2) == std::string_view::npos;
}

// Główny plik jest przekazywany przez pb. Demukser nie otwiera dodatkowych wejść.
int rejectAdditionalInput(AVFormatContext*, AVIOContext**, const char*, int, AVDictionary**)
{
    return AVERROR(EACCES);
}

struct Dictionary {
    AVDictionary* value = nullptr;
    ~Dictionary() { av_dict_free(&value); }
};

struct FileIoDeleter {
    void operator()(AVIOContext* file) const noexcept { avio_closep(&file); }
};

struct SharedReadFile {
    HANDLE handle = INVALID_HANDLE_VALUE;
    AVIOInterruptCB interrupt{};

    ~SharedReadFile()
    {
        if (handle != INVALID_HANDLE_VALUE) {
            CloseHandle(handle);
        }
    }

    [[nodiscard]] bool interrupted() const
    {
        return interrupt.callback && interrupt.callback(interrupt.opaque);
    }
};

int sharedRead(void* opaque, std::uint8_t* buffer, int size)
{
    const auto& file = *static_cast<SharedReadFile*>(opaque);
    if (file.interrupted()) {
        return AVERROR_EXIT;
    }
    DWORD read = 0;
    if (!ReadFile(file.handle, buffer, static_cast<DWORD>(size), &read, nullptr)) {
        return AVERROR(EIO);
    }
    return read ? static_cast<int>(read) : AVERROR_EOF;
}

std::int64_t sharedSeek(void* opaque, std::int64_t offset, int mode)
{
    const auto& file = *static_cast<SharedReadFile*>(opaque);
    if (file.interrupted()) {
        return AVERROR_EXIT;
    }
    LARGE_INTEGER position{};
    mode &= ~AVSEEK_FORCE;
    if (mode == AVSEEK_SIZE) {
        return GetFileSizeEx(file.handle, &position) ? position.QuadPart : AVERROR(EIO);
    }
    DWORD method;
    switch (mode) {
    case SEEK_SET:
        if (offset < 0) {
            return AVERROR(EINVAL);
        }
        method = FILE_BEGIN;
        break;
    case SEEK_CUR:
        method = FILE_CURRENT;
        break;
    case SEEK_END:
        method = FILE_END;
        break;
    default:
        return AVERROR(EINVAL);
    }
    LARGE_INTEGER distance{};
    distance.QuadPart = offset;
    return SetFilePointerEx(file.handle, distance, &position, method)
        ? position.QuadPart : AVERROR(EIO);
}

struct SharedFileIoDeleter {
    void operator()(AVIOContext* io) const noexcept
    {
        delete static_cast<SharedReadFile*>(io->opaque);
        av_freep(&io->buffer);
        avio_context_free(&io);
    }
};

using SharedFileIo = std::unique_ptr<AVIOContext, SharedFileIoDeleter>;

SharedFileIo openSharedRead(const std::string& path, const std::string& operation,
                            AVIOInterruptCB interrupt)
{
    auto file = std::make_unique<SharedReadFile>();
    file->interrupt = interrupt;
    const auto nativePath = std::filesystem::u8path(path);
    // Odczyt współistnieje z rezerwacją współdzielenia po otwarciu pliku do zapisu
    // i usuwania. Transakcja nadal blokuje nowe otwarcia do tych operacji.
    file->handle = CreateFileW(nativePath.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file->handle == INVALID_HANDLE_VALUE || GetFileType(file->handle) != FILE_TYPE_DISK) {
        return {};
    }
    FILE_ATTRIBUTE_TAG_INFO attributes{};
    if (!GetFileInformationByHandleEx(file->handle, FileAttributeTagInfo, &attributes,
                                      sizeof(attributes))
        || (attributes.FileAttributes
            & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_DIRECTORY))) {
        return {};
    }
    constexpr int bufferSize = 32 * 1024;
    auto* buffer = static_cast<std::uint8_t*>(av_malloc(bufferSize));
    if (!buffer) {
        throw AvInputError(operation + " — brak pamięci na bufor odczytu", AVERROR(ENOMEM));
    }
    SharedFileIo io(avio_alloc_context(buffer, bufferSize, 0, file.get(),
                                      sharedRead, nullptr, sharedSeek));
    if (!io) {
        av_free(buffer);
        throw AvInputError(operation + " — brak pamięci na kontekst odczytu", AVERROR(ENOMEM));
    }
    file.release();
    return io;
}

void checkInterrupted(AVIOInterruptCB interrupt, const std::string& operation)
{
    if (interrupt.callback && interrupt.callback(interrupt.opaque)) {
        throw AvInputError(operation + " — anulowano odczyt", AVERROR_EXIT);
    }
}

std::string checkedLocalPath(const std::string& path, const std::string& operation,
                             AVIOInterruptCB interrupt)
{
    checkInterrupted(interrupt, operation);
    if (!isLocalPath(path)) {
        throw AvInputError(operation + " — wymagana jest ścieżka lokalnego pliku", AVERROR(EINVAL));
    }

    std::error_code error;
    auto absolute = std::filesystem::absolute(std::filesystem::u8path(path), error).lexically_normal();
    absolute.make_preferred();
    if (error || absolute.root_name().native().size() != 2 || !absolute.has_root_directory()) {
        throw AvInputError(operation + " — nie można ustalić ścieżki na lokalnym dysku",
                           AVERROR(EINVAL));
    }
    if (GetDriveTypeW(absolute.root_path().c_str()) == DRIVE_REMOTE) {
        throw AvInputError(operation + " — dysk sieciowy", AVERROR(EACCES));
    }

    // Sprawdzenie od katalogu głównego pozwala odrzucić dowiązania i punkty
    // ponownej analizy przed sprawdzeniem ich potomków.
    auto componentPath = absolute.root_path();
    const auto relative = absolute.relative_path();
    for (const auto& component : relative) {
        checkInterrupted(interrupt, operation);
        componentPath /= component;
        const DWORD attributes = GetFileAttributesW(componentPath.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            const DWORD reason = GetLastError();
            if (reason == ERROR_FILE_NOT_FOUND || reason == ERROR_PATH_NOT_FOUND) {
                throw AvInputError(operation + " — plik nie istnieje", AVERROR(ENOENT));
            }
            throw AvInputError(operation + " — nie można uzyskać dostępu do pliku (kod Windows "
                                   + std::to_string(reason) + ")", AVERROR(EACCES));
        }
        if (attributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) {
            throw AvInputError(operation + " — ścieżka prowadzi przez dowiązanie lub urządzenie",
                               AVERROR(EACCES));
        }
        if (componentPath == absolute && (attributes & FILE_ATTRIBUTE_DIRECTORY)) {
            throw AvInputError(operation + " — wskazano katalog", AVERROR(EINVAL));
        }
    }
    if (relative.empty()) {
        throw AvInputError(operation + " — wskazano katalog główny dysku", AVERROR(EINVAL));
    }

    const auto utf8 = absolute.u8string();
    return {utf8.begin(), utf8.end()};
}

} // namespace

bool AvLibraryVersion::majorMatches() const noexcept
{
    return AV_VERSION_MAJOR(headerVersion) == AV_VERSION_MAJOR(runtimeVersion);
}

std::array<AvLibraryVersion, 6> avLibraryVersions() noexcept
{
    return {{
        {"avformat", LIBAVFORMAT_VERSION_INT, avformat_version()},
        {"avcodec", LIBAVCODEC_VERSION_INT, avcodec_version()},
        {"avutil", LIBAVUTIL_VERSION_INT, avutil_version()},
        {"avfilter", LIBAVFILTER_VERSION_INT, avfilter_version()},
        {"swscale", LIBSWSCALE_VERSION_INT, swscale_version()},
        {"swresample", LIBSWRESAMPLE_VERSION_INT, swresample_version()},
    }};
}

const AVCodec* findH264Decoder() noexcept
{
    return avcodec_find_decoder(AV_CODEC_ID_H264);
}

const AVCodec* findAacEncoder() noexcept
{
    return avcodec_find_encoder(AV_CODEC_ID_AAC);
}

std::string avError(std::string_view operation, int errorCode)
{
    char description[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(errorCode, description, sizeof(description));

    std::string message(operation);
    message += " — ";
    message += description;
    return message;
}

AvInputError::AvInputError(std::string_view operation, int errorCode)
    : std::runtime_error(avError(operation, errorCode)), errorCode_(errorCode)
{
}

void AvInputDeleter::operator()(AVFormatContext* context) const noexcept
{
    SharedFileIo shared(ownsSharedFileIo && context ? context->pb : nullptr);
    avformat_close_input(&context);
}

void AvDecoderDeleter::operator()(AVCodecContext* context) const noexcept
{
    avcodec_free_context(&context);
}

void AvFrameDeleter::operator()(AVFrame* frame) const noexcept
{
    av_frame_free(&frame);
}

void AvPacketDeleter::operator()(AVPacket* packet) const noexcept
{
    av_packet_free(&packet);
}

void setInputOpenObserver(InputOpenObserver observer)
{
    inputObserver.store(observer ? std::make_shared<const InputOpenObserver>(std::move(observer)) : nullptr);
}

AvInput openInput(const std::string& utf8Path)
{
    return detail::openInterruptibleInput(utf8Path, {});
}

AvInput detail::openInterruptibleInput(const std::string& utf8Path, AVIOInterruptCB interrupt,
                                       bool shareDelete)
{
    const std::string operation = "Otwarcie wejścia „" + utf8Path + "”";
    const std::string localPath = checkedLocalPath(utf8Path, operation, interrupt);
    checkInterrupted(interrupt, operation);
    Dictionary options;
    const int protocolResult = av_dict_set(&options.value, "protocol_whitelist", "file", 0);
    if (protocolResult < 0) {
        throw AvInputError(operation + " — ustawianie dozwolonego protokołu", protocolResult);
    }

    AVIOContext* file = nullptr;
    if (const auto observer = inputObserver.load()) {
        try {
            (*observer)(localPath);
        } catch (...) {
            // Obserwacja nie zmienia wyniku operacji wejścia.
        }
    }
    const int ioResult = shareDelete ? AVERROR(EACCES)
        : avio_open2(&file, localPath.c_str(), AVIO_FLAG_READ, &interrupt, &options.value);
    std::unique_ptr<AVIOContext, FileIoDeleter> io(file);
    SharedFileIo shared;
    if (ioResult == AVERROR(EACCES)) {
        checkInterrupted(interrupt, operation);
        shared = openSharedRead(localPath, operation, interrupt);
    }
    if (ioResult < 0 && !shared) {
        throw AvInputError(operation + (shareDelete ? " — nie można odczytać pliku (CreateFileW)"
            : " — nie można odczytać pliku (avio_open2)"), ioResult);
    }

    // Ogranicz autodetekcję do samodzielnych kontenerów i formatów audio.
    const int formatResult = av_dict_set(&options.value, "format_whitelist",
        "mov,mp4,m4a,3gp,3g2,mj2,aac,mp3,wav,flac,matroska,webm,ogg,avi,mpeg,mpegts", 0);
    const int whitelistResult = av_dict_set(&options.value, "protocol_whitelist", "file", 0);
    if (formatResult < 0 || whitelistResult < 0) {
        throw AvInputError(operation + " — ustawianie ograniczeń wejścia",
                           formatResult < 0 ? formatResult : whitelistResult);
    }

    AVFormatContext* context = avformat_alloc_context();
    if (!context) {
        throw AvInputError(operation + " — brak pamięci na kontekst wejścia", AVERROR(ENOMEM));
    }
    context->pb = shared ? shared.get() : io.get();
    context->interrupt_callback = interrupt;
    context->flags |= AVFMT_FLAG_CUSTOM_IO;
    context->io_open = rejectAdditionalInput;
    const int result = avformat_open_input(&context, localPath.c_str(), nullptr, &options.value);
    if (result < 0) {
        throw AvInputError(operation + " — pusty, uszkodzony lub nieobsługiwany plik "
                           "(avformat_open_input)", result);
    }
    if (shared) {
        shared.release();
        return AvInput(context, AvInputDeleter{true});
    }
    // Po udanym standardowym otwarciu avformat_close_input zamknie także plik.
    context->flags &= ~AVFMT_FLAG_CUSTOM_IO;
    context->pb = io.release();
    return AvInput(context);
}

namespace {

bool isSoftwareCodec(const AVCodec& codec)
{
    return (codec.capabilities & (AV_CODEC_CAP_HARDWARE | AV_CODEC_CAP_HYBRID)) == 0;
}

const AVCodec* findSoftwareDecoder(AVCodecID codecId)
{
    const auto* preferred = avcodec_find_decoder(codecId);
    if (!preferred || isSoftwareCodec(*preferred)) {
        return preferred;
    }

    void* iterator = nullptr;
    while (const auto* codec = av_codec_iterate(&iterator)) {
        if (codec->id == codecId && av_codec_is_decoder(codec) && isSoftwareCodec(*codec)) {
            return codec;
        }
    }
    return nullptr;
}

AVPixelFormat softwarePixelFormat(AVCodecContext*, const AVPixelFormat* formats)
{
    for (auto format = formats; *format != AV_PIX_FMT_NONE; ++format) {
        const auto* description = av_pix_fmt_desc_get(*format);
        if (description && !(description->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
            return *format;
        }
    }
    return AV_PIX_FMT_NONE;
}

AvDecoder createDecoder(const AVCodec& codec, const AVCodecParameters& parameters,
                        AVRational packetTimeBase, bool softwareOnly, int codecFlags = 0,
                        int threads = 1)
{
    AvDecoder context(avcodec_alloc_context3(&codec));
    if (!context) {
        throw std::runtime_error(avError(
            "Utworzenie kontekstu dekodera (avcodec_alloc_context3)", AVERROR(ENOMEM)));
    }

    const int copyResult = avcodec_parameters_to_context(context.get(), &parameters);
    if (copyResult < 0) {
        throw std::runtime_error(avError(
            "Ustawienie parametrów dekodera (avcodec_parameters_to_context)", copyResult));
    }
    context->pkt_timebase = packetTimeBase;
    context->flags |= codecFlags;
    if (softwareOnly) {
        context->get_format = softwarePixelFormat;
        if (threads > 1) {
            context->thread_count = threads;
            context->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
        }
    }

    const int openResult = avcodec_open2(context.get(), &codec, nullptr);
    if (openResult < 0) {
        throw std::runtime_error(avError("Otwarcie dekodera (avcodec_open2)", openResult));
    }
    return context;
}

} // namespace

AvDecoder openDecoder(const AVCodecParameters& parameters, AVRational packetTimeBase)
{
    const auto* codec = avcodec_find_decoder(parameters.codec_id);
    if (!codec) {
        throw std::runtime_error(avError(
            "Wyszukanie dekodera (avcodec_find_decoder)", AVERROR_DECODER_NOT_FOUND));
    }
    return createDecoder(*codec, parameters, packetTimeBase, false);
}

AvDecoder openSoftwareDecoder(const AVCodecParameters& parameters, AVRational packetTimeBase)
{
    return detail::openSoftwareDecoderWithFlags(parameters, packetTimeBase, 0);
}

AvDecoder detail::openSoftwareDecoderWithFlags(const AVCodecParameters& parameters,
                                              AVRational packetTimeBase, int codecFlags, int threads)
{
    const auto* codec = findSoftwareDecoder(parameters.codec_id);
    if (!codec) {
        throw std::runtime_error(avError(
            "Wyszukanie dekodera programowego (avcodec_find_decoder, av_codec_iterate)",
            AVERROR_DECODER_NOT_FOUND));
    }
    return createDecoder(*codec, parameters, packetTimeBase, true, codecFlags, threads);
}

AvFrame makeFrame()
{
    AvFrame frame(av_frame_alloc());
    if (!frame) {
        throw std::runtime_error(avError("Utworzenie ramki (av_frame_alloc)", AVERROR(ENOMEM)));
    }
    return frame;
}

AvPacket makePacket()
{
    AvPacket packet(av_packet_alloc());
    if (!packet) {
        throw std::runtime_error(avError("Utworzenie pakietu (av_packet_alloc)", AVERROR(ENOMEM)));
    }
    return packet;
}

} // namespace montaz::media
