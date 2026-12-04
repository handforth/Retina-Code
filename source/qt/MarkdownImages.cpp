// Images in Markdown previews: one entry per image, shared by every preview in the process. MarkdownPreview.cpp
// includes it, and draws the images, asks for their pixels, and takes the workers' results.
//
// An image's size is known the first time it's laid out: a local file's header is read then, and for a URL the disk
// cache's note of it, so the space held for it never moves. Pixels are decoded by worker threads at the size they're
// drawn, and given up two seconds after no preview draws them. URLs are fetched by the workers with WinHTTP, Windows'
// own HTTP library, which the exe loads only when the first URL is fetched, into a disk cache that keeps them across
// runs and works offline.

#include <QImageReader>
#include <QStandardPaths>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#ifdef _WIN32
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#endif

static const QEvent::Type IMAGE_JOBS_DONE_EVENT = QEvent::Type(QEvent::User + 3);    // TextView's search is User + 2
static const int IMAGE_WORKER_LIMIT = 4;
static const int IMAGE_WORKER_IDLE_SECONDS = 30;          // a worker with nothing to do for this long ends
static const qint64 IMAGE_RELEASE_MILLISECONDS = 2000;    // pixels no preview has drawn for this long are given up
static const uint32_t IMAGE_SIZE_LIMIT = 25 << 20;        // a fetched image's bytes, at most
static const qint64 IMAGE_CACHE_LIMIT = qint64(100) << 20;
static const qint64 IMAGE_DEFAULT_MAX_AGE = 24 * 60 * 60;  // seconds a fetched image is fresh when its server doesn't say
static const uint32_t NO_IMAGE = UINT32_MAX;

// Where an image's bytes are: being fetched, in a file (the image's own, or the disk cache's copy), or nowhere it
// could get them.
enum class MarkdownImageState : uint8_t { Fetching, OnDisk, Failed };

struct MarkdownImage {
    uint64_t hash;
    QString source;                  // a URL, or a file's absolute path
    QString disk_path;               // the file holding its bytes
    MarkdownImageState state;
    bool is_decoding;                // a worker is decoding it, or its next frame
    int natural_width, natural_height;    // 0 by 0 until known
    QImage pixels;                   // decoded at the size it's drawn, or null
    QImageReader *animation;         // an animated image's reader, which decodes its frames one by one, or null
    qint64 next_frame_time;          // on the image clock, when the animation's next frame is due
    qint64 last_drawn_time;
};

enum class MarkdownImageJobKind : uint8_t { Fetch, Decode };

// Work for a worker, and what it found.
struct MarkdownImageJob {
    uint32_t image;
    MarkdownImageJobKind kind;
    QString source, disk_path;
    QSize size;                      // Decode: the size in pixels to decode at
    QImageReader *animation;         // Decode: an animated image's reader, whose next frame is wanted

    bool is_failed;
    bool is_changed;                 // Fetch: the bytes on disk are new
    int natural_width, natural_height;
    QImage pixels;
    int frame_delay;                 // Decode: milliseconds this frame shows, for an animation
};

// Receives the workers' results, and runs the timers for animations and for giving up pixels. MarkdownPreview.cpp
// defines what it does.
struct MarkdownImageEvents : QObject {
    QBasicTimer animation_timer, release_timer;

    bool event(QEvent *event) override;
    void timerEvent(QTimerEvent *event) override;
};

struct MarkdownImageData {
    std::vector<MarkdownImage> images;
    std::unordered_map<uint64_t, uint32_t> image_indexes;    // by the hash of the source
    QElapsedTimer clock;
    MarkdownImageEvents *events = nullptr;
    QString cache_folder;

    // The workers and their jobs, guarded by lock.
    std::mutex lock;
    std::condition_variable job_added;
    std::vector<MarkdownImageJob> waiting_jobs, finished_jobs;
    int worker_count = 0, idle_worker_count = 0;
#ifdef _WIN32
    HINTERNET http_session = nullptr;
#endif
};

// Never freed, since a worker may still be fetching as the process ends.
static MarkdownImageData &image_data = *new MarkdownImageData;

//
// The disk cache: for each URL, <hash>.bin with its bytes and <hash>.head, a few lines saying when it was fetched,
// for how many seconds it stays fresh, its ETag and Last-Modified, and the image's size.
//

// FNV-1a of an image's source, which names its entry and its files in the disk cache.
static uint64_t hash_image_source(const QString &source)
{
    uint64_t hash = 0xcbf29ce484222325ull;
    for (QChar character : source)
        hash = (hash ^ character.unicode()) * 0x100000001b3ull;
    return hash;
}

struct MarkdownCacheNote {
    qint64 fetched_time, max_age;    // seconds since the epoch, and seconds
    QString etag, last_modified;
    int width, height;
};

static QString image_cache_path(uint64_t hash, const char *extension)
{
    return image_data.cache_folder + QStringLiteral("/%1.").arg(hash, 16, 16, QChar(u'0')) + QLatin1String(extension);
}

static bool read_cache_note(uint64_t hash, MarkdownCacheNote &note)
{
    QFile file(image_cache_path(hash, "head"));
    if (!file.open(QIODevice::ReadOnly))
        return false;
    QList<QByteArray> lines = file.readAll().split('\n');
    if (lines.size() < 6)
        return false;
    note.fetched_time = lines[0].toLongLong();
    note.max_age = lines[1].toLongLong();
    note.etag = QString::fromUtf8(lines[2]);
    note.last_modified = QString::fromUtf8(lines[3]);
    note.width = lines[4].toInt();
    note.height = lines[5].toInt();
    return true;
}

static void write_cache_note(uint64_t hash, const MarkdownCacheNote &note)
{
    QFile file(image_cache_path(hash, "head"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return;
    QByteArray text = QByteArray::number(note.fetched_time) + '\n' + QByteArray::number(note.max_age) + '\n' + note.etag.toUtf8() + '\n' +
                      note.last_modified.toUtf8() + '\n' + QByteArray::number(note.width) + '\n' + QByteArray::number(note.height) + '\n';
    file.write(text);
}

// Keeps the cache under its limit, deleting the files fetched longest ago.
static void trim_image_cache()
{
    QFileInfoList files = QDir(image_data.cache_folder).entryInfoList(QDir::Files, QDir::Time | QDir::Reversed);
    qint64 total = 0;
    for (const QFileInfo &file : files)
        total += file.size();
    for (qsizetype index = 0; index < files.size() && total > IMAGE_CACHE_LIMIT; ++index) {
        total -= files[index].size();
        QFile::remove(files[index].absoluteFilePath());
    }
}

//
// Fetching.
//

#ifdef _WIN32
// One HTTP header of a response, or empty.
static QString read_http_header(HINTERNET request, DWORD header)
{
    wchar_t value[512];
    DWORD size = sizeof value;
    if (!WinHttpQueryHeaders(request, header, WINHTTP_HEADER_NAME_BY_INDEX, value, &size, WINHTTP_NO_HEADER_INDEX))
        return QString();
    return QString::fromWCharArray(value, int(size / sizeof(wchar_t)));
}

// Gets a URL with WinHTTP, following redirects, asking only for changes since the note when there is one. Fills body
// on 200 and the note's validators and age. Returns the status, 200 or 304, or 0 when it failed: no connection, a
// timeout, another status, or more than the size limit.
static int fetch_url(const QString &url, const MarkdownCacheNote *old_note, std::vector<char> &body, MarkdownCacheNote &note)
{
    // One session for the process, made by the first fetch. Connections time out after 5 s, transfers after 15 s.
    {
        std::lock_guard<std::mutex> hold(image_data.lock);
        if (!image_data.http_session) {
            image_data.http_session = WinHttpOpen(L"Retina Code", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
            if (image_data.http_session)
                WinHttpSetTimeouts(image_data.http_session, 5000, 5000, 15000, 15000);
        }
    }
    if (!image_data.http_session)
        return 0;

    std::wstring wide_url = url.toStdWString();
    URL_COMPONENTS parts = {};
    parts.dwStructSize = sizeof parts;
    parts.dwHostNameLength = DWORD(-1);
    parts.dwUrlPathLength = DWORD(-1);
    parts.dwExtraInfoLength = DWORD(-1);
    if (!WinHttpCrackUrl(wide_url.c_str(), 0, 0, &parts))
        return 0;
    std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength + parts.dwExtraInfoLength);

    int status = 0;
    HINTERNET connection = WinHttpConnect(image_data.http_session, host.c_str(), parts.nPort, 0);
    DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags) : nullptr;
    if (request) {
        DWORD no_cookies = WINHTTP_DISABLE_COOKIES;
        WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &no_cookies, sizeof no_cookies);

        // A cached copy is asked about, not fetched again, when it hasn't changed.
        std::wstring headers;
        if (old_note && !old_note->etag.isEmpty())
            headers += L"If-None-Match: " + old_note->etag.toStdWString() + L"\r\n";
        if (old_note && !old_note->last_modified.isEmpty())
            headers += L"If-Modified-Since: " + old_note->last_modified.toStdWString() + L"\r\n";

        if (WinHttpSendRequest(request, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), DWORD(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(request, nullptr)) {
            DWORD code = 0, size = sizeof code;
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX);
            status = code == 200 || code == 304 ? int(code) : 0;

            // How long it stays fresh: Cache-Control's max-age, or a day.
            note.etag = read_http_header(request, WINHTTP_QUERY_ETAG);
            note.last_modified = read_http_header(request, WINHTTP_QUERY_LAST_MODIFIED);
            QString cache_control = read_http_header(request, WINHTTP_QUERY_CACHE_CONTROL);
            qsizetype max_age_at = cache_control.indexOf(QStringLiteral("max-age="));
            note.max_age = max_age_at >= 0 ? QStringView(cache_control).mid(max_age_at + 8).split(u',').first().toLongLong() : IMAGE_DEFAULT_MAX_AGE;

            body.clear();
            while (status == 200) {
                DWORD available = 0;
                if (!WinHttpQueryDataAvailable(request, &available)) {
                    status = 0;
                    break;
                }
                if (available == 0)
                    break;
                size_t old_size = body.size();
                if (old_size + available > IMAGE_SIZE_LIMIT) {
                    status = 0;
                    break;
                }
                body.resize(old_size + available);
                DWORD read = 0;
                if (!WinHttpReadData(request, body.data() + old_size, available, &read)) {
                    status = 0;
                    break;
                }
                body.resize(old_size + read);
            }
        }
        WinHttpCloseHandle(request);
    }
    if (connection)
        WinHttpCloseHandle(connection);
    return status;
}
#else
static int fetch_url(const QString &, const MarkdownCacheNote *, std::vector<char> &, MarkdownCacheNote &)
{
    return 0;
}
#endif

//
// The workers.
//

// A fetch: the URL into the disk cache, or only its note's time when the server says the cached copy is current. A
// failed fetch that has a cached copy keeps it, so images show offline.
static void run_fetch_job(MarkdownImageJob &job, uint64_t hash)
{
    MarkdownCacheNote old_note = {};
    bool has_old = read_cache_note(hash, old_note) && QFile::exists(job.disk_path);
    MarkdownCacheNote note = {};
    std::vector<char> body;
    int status = fetch_url(job.source, has_old ? &old_note : nullptr, body, note);
    note.fetched_time = QDateTime::currentSecsSinceEpoch();

    if (status == 304 && has_old) {
        note.width = old_note.width;
        note.height = old_note.height;
        write_cache_note(hash, note);
    } else if (status == 200) {
        // The bytes go to a new file that then takes the old one's place, so a decode reading it never sees half.
        QString temporary = job.disk_path + QStringLiteral(".part");
        QFile file(temporary);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            file.write(body.data(), qint64(body.size()));
            file.close();
            QFile::remove(job.disk_path);
            QFile::rename(temporary, job.disk_path);
        }
        job.is_changed = true;
    }

    // New bytes that are an image get their note, and the cache is kept under its limit.
    QSize size = QImageReader(job.disk_path).size();
    if (status == 200 && size.isValid()) {
        note.width = size.width();
        note.height = size.height();
        write_cache_note(hash, note);
        trim_image_cache();
    }
    job.is_failed = !size.isValid();
    job.natural_width = size.width();
    job.natural_height = size.height();
}

// A decode at the job's size: the image, or an animation's next frame, from the start again after its last.
static void run_decode_job(MarkdownImageJob &job)
{
    QImageReader *reader = job.animation;
    if (!reader) {
        reader = new QImageReader(job.disk_path);
        reader->setScaledSize(job.size);
    }
    job.pixels = reader->read();
    if (job.pixels.isNull() && job.animation) {
        delete reader;
        reader = new QImageReader(job.disk_path);
        reader->setScaledSize(job.size);
        job.pixels = reader->read();
    }
    job.is_failed = job.pixels.isNull();

    bool is_animated = !job.is_failed && reader->supportsAnimation() && reader->imageCount() != 1;
    job.frame_delay = is_animated ? qMax(20, reader->nextImageDelay()) : 0;
    if (!is_animated) {
        delete reader;
        reader = nullptr;
    }
    job.animation = reader;
}

static void run_image_worker()
{
    std::unique_lock<std::mutex> hold(image_data.lock);
    while (true) {
        // Waiting for a job; ending after a while with none.
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(IMAGE_WORKER_IDLE_SECONDS);
        image_data.idle_worker_count += 1;
        while (image_data.waiting_jobs.empty()) {
            if (image_data.job_added.wait_until(hold, deadline) == std::cv_status::timeout && image_data.waiting_jobs.empty()) {
                image_data.idle_worker_count -= 1;
                image_data.worker_count -= 1;
                return;
            }
        }
        image_data.idle_worker_count -= 1;

        MarkdownImageJob job = std::move(image_data.waiting_jobs.front());
        image_data.waiting_jobs.erase(image_data.waiting_jobs.begin());
        hold.unlock();

        if (job.kind == MarkdownImageJobKind::Fetch)
            run_fetch_job(job, hash_image_source(job.source));
        else
            run_decode_job(job);

        // The main thread hears once for any number of finished jobs.
        hold.lock();
        image_data.finished_jobs.push_back(std::move(job));
        if (image_data.finished_jobs.size() == 1)
            QCoreApplication::postEvent(image_data.events, new QEvent(IMAGE_JOBS_DONE_EVENT));
    }
}

static void add_image_job(MarkdownImageJob job)
{
    std::lock_guard<std::mutex> hold(image_data.lock);
    image_data.waiting_jobs.push_back(std::move(job));
    if (image_data.idle_worker_count == 0 && image_data.worker_count < IMAGE_WORKER_LIMIT) {
        image_data.worker_count += 1;
        std::thread(run_image_worker).detach();
    }
    image_data.job_added.notify_one();
}

//
// Entries.
//

// The entry for an image, made the first time it's asked for: a URL, or a file's absolute path. A file's size is read
// from its header at once. A URL's comes from the disk cache when it's there, and the URL is fetched again in the
// background once the cached copy is past its age; otherwise it's fetched, and its size is known when it arrives.
static uint32_t find_markdown_image(const QString &source)
{
    uint64_t hash = hash_image_source(source);
    std::unordered_map<uint64_t, uint32_t>::iterator found = image_data.image_indexes.find(hash);
    if (found != image_data.image_indexes.end() && image_data.images[found->second].source == source)
        return found->second;

    if (!image_data.events) {
        image_data.events = new MarkdownImageEvents;
        image_data.clock.start();
#ifdef _WIN32
        image_data.cache_folder = qEnvironmentVariable("LOCALAPPDATA") + QStringLiteral("/Retina Code/images");
#else
        image_data.cache_folder = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation) + QStringLiteral("/Retina Code/images");
#endif
        QDir().mkpath(image_data.cache_folder);
    }

    MarkdownImage image = {};
    image.hash = hash;
    image.source = source;
    uint32_t index = uint32_t(image_data.images.size());
    bool is_url = source.startsWith(QStringLiteral("http://")) || source.startsWith(QStringLiteral("https://"));
    if (is_url) {
        image.disk_path = image_cache_path(hash, "bin");
        MarkdownCacheNote note = {};
        bool is_cached = read_cache_note(hash, note) && QFile::exists(image.disk_path);
        image.state = is_cached ? MarkdownImageState::OnDisk : MarkdownImageState::Fetching;
        image.natural_width = is_cached ? note.width : 0;
        image.natural_height = is_cached ? note.height : 0;
        if (!is_cached || QDateTime::currentSecsSinceEpoch() - note.fetched_time > note.max_age)
            add_image_job({index, MarkdownImageJobKind::Fetch, source, image.disk_path});
    } else {
        image.disk_path = source;
        QSize size = QImageReader(source).size();
        image.state = size.isValid() ? MarkdownImageState::OnDisk : MarkdownImageState::Failed;
        image.natural_width = size.width();
        image.natural_height = size.height();
    }

    image_data.images.push_back(image);
    if (found == image_data.image_indexes.end())
        image_data.image_indexes[hash] = index;
    return index;
}

// Asks a worker for an image's pixels at a size, or its animation's next frame, unless one is already at it.
static void decode_markdown_image(uint32_t index, QSize size)
{
    MarkdownImage &image = image_data.images[index];
    if (image.is_decoding || image.state != MarkdownImageState::OnDisk)
        return;
    image.is_decoding = true;
    MarkdownImageJob job = {index, MarkdownImageJobKind::Decode, image.source, image.disk_path, size, image.animation};
    add_image_job(job);
}
