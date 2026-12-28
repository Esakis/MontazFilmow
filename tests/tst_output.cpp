#include "export/OutputTransaction.h"
#include "media/Probe.h"
#include "media/VideoReader.h"

#include <QtTest>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QUuid>

#include <windows.h>
#include <aclapi.h>
#include <array>
#include <cstring>
#include <filesystem>
#include <functional>
#include <span>
#include <stdexcept>
#include <vector>

using namespace montaz::exporting;
namespace fs = std::filesystem;

namespace {
fs::path path(const QString& s) { return fs::path(s.toStdWString()); }
QString text(const fs::path& p) { return QString::fromStdWString(p.wstring()); }
QByteArray readFile(const QString& p) {
    QFile f(p);
    if (!f.open(QIODevice::ReadOnly)) throw std::runtime_error("read failed");
    return f.readAll();
}
QByteArray readPartial(const fs::path& p) {
    struct Handle { HANDLE value; ~Handle() { if (value != INVALID_HANDLE_VALUE) CloseHandle(value); } };
    Handle file{CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)};
    if (file.value == INVALID_HANDLE_VALUE)
        throw std::runtime_error("CreateFileW partial failed, Windows " + std::to_string(GetLastError()));
    QByteArray result;
    std::array<char, 65536> buffer{};
    for (;;) {
        DWORD count = 0;
        if (!ReadFile(file.value, buffer.data(), static_cast<DWORD>(buffer.size()), &count, nullptr))
            throw std::runtime_error("ReadFile partial failed, Windows " + std::to_string(GetLastError()));
        if (!count) break;
        result.append(buffer.data(), static_cast<qsizetype>(count));
    }
    return result;
}
void putFile(const QString& p, const QByteArray& data) {
    QFile f(p);
    if (!f.open(QIODevice::WriteOnly | QIODevice::NewOnly) || f.write(data) != data.size())
        throw std::runtime_error("exclusive test file creation failed");
}
void write(OutputTransaction& tx, const QByteArray& bytes) {
    tx.write(std::as_bytes(std::span(bytes.constData(), static_cast<size_t>(bytes.size()))));
}
bool fails(const std::function<void()>& f) {
    try { f(); } catch (const OutputError& e) {
        qInfo().noquote() << "OutputError:" << e.what() << "Windows:" << e.windowsCode();
        return *e.what() != '\0';
    }
    return false;
}

// Every case has a new directory; failed cleanup is deliberately left for inspection.
struct Sandbox {
    QString dir, source, project, other, target;
    QByteArray sourceBytes;
    std::array<fs::path, 2> protectedPaths;
    Sandbox() {
        dir = QStringLiteral(OUTPUT_PATH) + QLatin1Char('/') + QUuid::createUuid().toString(QUuid::WithoutBraces);
        if (!QDir().mkpath(dir)) throw std::runtime_error("cannot create test directory");
        source = dir + QStringLiteral("/A.mp4");
        project = dir + QStringLiteral("/projekt.montaz");
        other = dir + QStringLiteral("/cudzy.partial.mp4");
        target = dir + QStringLiteral("/wynik.mp4");
        if (!QFile::copy(QStringLiteral(FIXTURES_PATH) + QStringLiteral("/A.mp4"), source))
            throw std::runtime_error("cannot copy fixture A");
        sourceBytes = readFile(source);
        if (sourceBytes.isEmpty()) throw std::runtime_error("empty fixture A");
        putFile(project, QByteArray("projekt kontrolny\n"));
        putFile(other, QByteArray("cudzy plik roboczy\n"));
        protectedPaths = {path(source), path(project)};
        qInfo().noquote() << "Katalog:" << dir << "A:" << source << "projekt:" << project
                          << "cudzy partial:" << other << "cel:" << target;
    }
    void intact(const QStringList& retained = {}) const {
        QCOMPARE(readFile(source), sourceBytes);
        QCOMPARE(readFile(project), QByteArray("projekt kontrolny\n"));
        QCOMPARE(readFile(other), QByteArray("cudzy plik roboczy\n"));
        const auto entries = QDir(dir).entryList({QStringLiteral("*.partial.mp4")}, QDir::Files | QDir::Hidden | QDir::System);
        qInfo() << "Zachowane A, projekt i cudze pliki; partial:" << entries;
        QCOMPARE(entries.size(), 1 + retained.size());
        QVERIFY(entries.contains(QStringLiteral("cudzy.partial.mp4")));
        for (const auto& name : retained) QVERIFY(entries.contains(name));
    }
};

// Restore the exact original DACL even if a test assertion returns early.
class DenyCreate {
    std::wstring name_;
    PSECURITY_DESCRIPTOR descriptor_ = nullptr;
    PACL old_ = nullptr;
    PACL replacement_ = nullptr;
    bool changed_ = false;
    SECURITY_DESCRIPTOR_CONTROL oldControl_ = 0;
public:
    explicit DenyCreate(const fs::path& directory) : name_(directory.wstring()) {
        DWORD status = GetNamedSecurityInfoW(name_.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                             nullptr, nullptr, &old_, nullptr, &descriptor_);
        if (status != ERROR_SUCCESS) throw std::runtime_error("GetNamedSecurityInfo failed");
        DWORD revision = 0;
        if (!GetSecurityDescriptorControl(descriptor_, &oldControl_, &revision)) throw std::runtime_error("GetSecurityDescriptorControl failed");
        HANDLE token = nullptr;
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) throw std::runtime_error("OpenProcessToken failed");
        DWORD length = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &length);
        std::vector<std::byte> buffer(length);
        const BOOL ok = GetTokenInformation(token, TokenUser, buffer.data(), length, &length);
        CloseHandle(token);
        if (!ok) throw std::runtime_error("GetTokenInformation failed");
        EXPLICIT_ACCESSW entry{};
        entry.grfAccessPermissions = FILE_ADD_FILE;
        entry.grfAccessMode = DENY_ACCESS;
        entry.grfInheritance = NO_INHERITANCE;
        entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        entry.Trustee.TrusteeType = TRUSTEE_IS_USER;
        entry.Trustee.ptstrName = static_cast<LPWSTR>(reinterpret_cast<void*>(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid));
        status = SetEntriesInAclW(1, &entry, old_, &replacement_);
        if (status != ERROR_SUCCESS) throw std::runtime_error("SetEntriesInAcl failed");
        status = SetNamedSecurityInfoW(name_.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                                       nullptr, nullptr, replacement_, nullptr);
        if (status != ERROR_SUCCESS) throw std::runtime_error("setting test DACL failed");
        changed_ = true;
    }
    DWORD restore() {
        if (!changed_) return ERROR_SUCCESS;
        const SECURITY_INFORMATION flags = DACL_SECURITY_INFORMATION | ((oldControl_ & SE_DACL_PROTECTED)
            ? PROTECTED_DACL_SECURITY_INFORMATION : UNPROTECTED_DACL_SECURITY_INFORMATION);
        const DWORD status = SetNamedSecurityInfoW(name_.data(), SE_FILE_OBJECT, flags,
                                                   nullptr, nullptr, old_, nullptr);
        if (status == ERROR_SUCCESS) changed_ = false;
        return status;
    }
    bool restoredExactly() const {
        PSECURITY_DESCRIPTOR current=nullptr; PACL acl=nullptr;
        const DWORD status=GetNamedSecurityInfoW(const_cast<LPWSTR>(name_.c_str()),SE_FILE_OBJECT,DACL_SECURITY_INFORMATION,
                                                nullptr,nullptr,&acl,nullptr,&current);
        if (status!=ERROR_SUCCESS) return false;
        SECURITY_DESCRIPTOR_CONTROL control=0; DWORD revision=0;
        bool equal=GetSecurityDescriptorControl(current,&control,&revision)
            && ((control & SE_DACL_PROTECTED)==(oldControl_ & SE_DACL_PROTECTED));
        if (!old_ || !acl) equal=equal && old_==acl;
        else equal=equal && old_->AclSize==acl->AclSize && std::memcmp(old_,acl,old_->AclSize)==0;
        LocalFree(current); return equal;
    }
    ~DenyCreate() { if (changed_) static_cast<void>(restore()); if (replacement_) LocalFree(replacement_); if (descriptor_) LocalFree(descriptor_); }
};
}

class OutputTest : public QObject {
    Q_OBJECT
private slots:
    void success();
    void protectedAndExisting();
    void invalidAndMissing();
    void lifecycle();
    void ioFailures();
    void conflict();
    void deniedDirectory();
    void simultaneousCommit();
    void rollbackNameReuse();
    void externalMutation();
};

void OutputTest::success() try {
    Sandbox s;
    s.target = s.dir + QString::fromUtf8("/zażółć gęślą.mp4");
    QString partial;
    {
        OutputTransaction tx(path(s.target), s.protectedPaths);
        partial = text(tx.partialPath());
        qInfo().noquote() << "Plik roboczy:" << partial << "wynik:" << s.target;
        QVERIFY(partial.endsWith(QStringLiteral(".partial.mp4")));
        QCOMPARE(QFileInfo(partial).absolutePath(), QFileInfo(s.target).absolutePath());
        write(tx, s.sourceBytes);
        QCOMPARE(tx.size(), static_cast<std::int64_t>(s.sourceBytes.size()));
        tx.closeForVerification();
        bool called = false;
        tx.verify([&](const fs::path& p) {
            called = true;
            const auto bytes = readPartial(p);
            const bool bytesMatch = bytes == s.sourceBytes;
            qInfo() << "Windows ReadFile partial bajty:" << bytes.size() << "zgodne:" << bytesMatch;
            const auto info = montaz::media::probe(p);
            if (!info) { qInfo().noquote() << "Probe partial:" << QString::fromStdString(info.error) << "Windows:" << GetLastError(); return false; }
            qInfo() << "Probe partial: OK";
            montaz::media::VideoReader reader;
            const auto opened = reader.open(p);
            if (!opened) { qInfo().noquote() << "VideoReader partial:" << QString::fromStdString(opened.error) << "Windows:" << GetLastError(); return false; }
            const auto frame=reader.next();
            if (frame.status!=montaz::media::VideoReadStatus::Frame) {
                qInfo().noquote() << "Odczyt klatki partial:" << QString::fromStdString(frame.error); return false;
            }
            if (!frame.frame || !frame.frame->presentationUs || *frame.frame->presentationUs != 0 || frame.frame->presentationIndex != 0) {
                qInfo() << "VideoReader partial: niepoprawny czas lub indeks pierwszej klatki";
                return false;
            }
            qInfo() << "VideoReader partial: pierwsza klatka, indeks 0, czas us:" << *frame.frame->presentationUs;
            return bytesMatch;
        });
        QVERIFY(called);
        QVERIFY(!QFileInfo::exists(s.target));
        tx.commit();
    }
    QCOMPARE(readFile(s.target), s.sourceBytes);
    QVERIFY(!QFileInfo::exists(partial));
    for (const auto& command : {QStringLiteral(FFPROBE_PATH), QStringLiteral(FFMPEG_PATH)}) {
        QProcess process;
        QStringList args;
        if (command == QStringLiteral(FFPROBE_PATH)) args = {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-show_format"), s.target};
        else args = {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-xerror"), QStringLiteral("-i"), s.target, QStringLiteral("-f"), QStringLiteral("null"), QStringLiteral("-")};
        process.start(command, args);
        QVERIFY2(process.waitForStarted(10000), qPrintable(process.errorString()));
        if (!process.waitForFinished(120000)) { process.kill(); process.waitForFinished(); QFAIL("FFmpeg timeout"); }
        qInfo().noquote() << command << "exit" << process.exitCode() << process.readAllStandardError();
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), 0);
    }
    s.intact();
} catch (const std::exception& e) {
    QFAIL(e.what());
} catch (...) {
    QFAIL("Unknown exception in output test");
}

void OutputTest::protectedAndExisting() try {
    for (int variant = 0; variant < 6; ++variant) {
        Sandbox s;
        QString dest;
        if (variant == 0) dest = s.source;
        if (variant == 1) dest = s.project;
        if (variant == 2) { dest = s.target; putFile(dest, "istniejący wynik"); }
        if (variant == 3) dest = s.dir + QStringLiteral("/a.MP4");
        if (variant == 4) dest = s.dir + QStringLiteral("/./child/../A.mp4");
        if (variant == 4) QVERIFY(QDir().mkdir(s.dir + QStringLiteral("/child")));
        if (variant == 5) {
            dest = s.dir + QStringLiteral("/hardlink.mp4");
            QVERIFY2(CreateHardLinkW(reinterpret_cast<LPCWSTR>(dest.utf16()), reinterpret_cast<LPCWSTR>(s.source.utf16()), nullptr), "Nie utworzono dowiązania NTFS");
        }
        QVERIFY(fails([&] { OutputTransaction tx(path(dest), s.protectedPaths); }));
        if (variant == 2) QCOMPARE(readFile(dest), QByteArray("istniejący wynik"));
        if (variant == 5) QCOMPARE(readFile(dest), s.sourceBytes);
        s.intact();
    }
} catch (const std::exception& e) {
    QFAIL(e.what());
} catch (...) {
    QFAIL("Unknown exception in output test");
}

void OutputTest::invalidAndMissing() try {
    for (int variant = 0; variant < 2; ++variant) {
        Sandbox s;
        const QString dest = variant == 0 ? s.dir + QStringLiteral("/CON.mp4") : s.dir + QStringLiteral("/nie-istnieje/wynik.mp4");
        QVERIFY(fails([&] { OutputTransaction tx(path(dest), s.protectedPaths); }));
        QVERIFY(!QFileInfo::exists(dest));
        s.intact();
    }
} catch (const std::exception& e) {
    QFAIL(e.what());
} catch (...) {
    QFAIL("Unknown exception in output test");
}

void OutputTest::lifecycle() try {
    for (int variant = 0; variant < 5; ++variant) {
        Sandbox s;
        QString partial;
        {
            OutputTransaction tx(path(s.target), s.protectedPaths);
            partial = text(tx.partialPath());
            write(tx, QByteArray("abcdefghijkl"));
            if (variant == 0) {
                QVERIFY(fails([&] { tx.verify([](const fs::path&) { return true; }); }));
                QVERIFY(fails([&] { tx.commit(); }));
            }
            if (variant == 1) { tx.closeForVerification(); QVERIFY(fails([&] { tx.commit(); })); }
            if (variant == 2) { tx.closeForVerification(); QVERIFY(fails([&] { tx.verify([](const fs::path&) { return false; }); })); QVERIFY(fails([&] { tx.commit(); })); }
            if (variant == 3) {
                tx.closeForVerification();
                bool caught = false;
                try { tx.verify([](const fs::path&) -> bool { throw std::runtime_error("verifier marker"); }); }
                catch (const std::exception& e) { caught = QByteArray(e.what()).contains("verifier marker"); }
                QVERIFY(caught);
                QVERIFY(fails([&] { tx.commit(); }));
            }
            if (variant != 4) { tx.rollback(); tx.rollback(); }
        }
        QVERIFY(!QFileInfo::exists(partial));
        QVERIFY(!QFileInfo::exists(s.target));
        s.intact();
    }
    Sandbox s;
    QString partial;
    {
        OutputTransaction tx(path(s.target), s.protectedPaths);
        partial = text(tx.partialPath());
        write(tx, "abcdefghij");
        QCOMPARE(tx.seek(2, SeekOrigin::Begin), std::int64_t(2));
        write(tx, "XY");
        QCOMPARE(tx.size(), std::int64_t(10));
        QCOMPARE(tx.seek(0, SeekOrigin::End), std::int64_t(10));
        write(tx, "!");
        QCOMPARE(tx.size(), std::int64_t(11));
        tx.closeForVerification();
        tx.verify([](const fs::path& p) { return readPartial(p) == QByteArray("abXYefghij!"); });
        tx.commit();
    }
    QCOMPARE(readFile(s.target), QByteArray("abXYefghij!"));
    QVERIFY(!QFileInfo::exists(partial));
    s.intact();
} catch (const std::exception& e) {
    QFAIL(e.what());
} catch (...) {
    QFAIL("Unknown exception in output test");
}

void OutputTest::ioFailures() try {
    for (int variant = 0; variant < 3; ++variant) {
        Sandbox s;
        QString partial;
        {
            OutputOptions options;
            if (variant < 2) options.failAfterBytes = 5;
            else options.failFlush = true;
            OutputTransaction tx(path(s.target), s.protectedPaths, options);
            partial = text(tx.partialPath());
            if (variant == 0) {
                write(tx,"01234"); QCOMPARE(tx.size(),std::int64_t(5));
                DWORD code=ERROR_SUCCESS;
                try { write(tx,"5"); } catch (const OutputError& e) { code=e.windowsCode(); qInfo() << "Szosty bajt Windows:" << code; }
                QCOMPARE(code,DWORD(ERROR_DISK_FULL));
                QVERIFY2(!QFileInfo::exists(partial),"Blad ma natychmiast usunac wlasny partial");
            } else if (variant == 1) {
                DWORD code=ERROR_SUCCESS;
                try { write(tx,"0123456789"); } catch (const OutputError& e) { code=e.windowsCode(); qInfo() << "Zapis przecinajacy limit Windows:" << code; }
                QCOMPARE(code,DWORD(ERROR_DISK_FULL));
                QVERIFY2(!QFileInfo::exists(partial),"Przekroczenie limitu ma natychmiast usunac wlasny partial");
            } else {
                write(tx, "0123456789");
                QVERIFY(fails([&] { tx.closeForVerification(); }));
            }
            QVERIFY(fails([&] { tx.commit(); }));
        }
        QVERIFY(!QFileInfo::exists(partial));
        QVERIFY(!QFileInfo::exists(s.target));
        s.intact();
    }
} catch (const std::exception& e) {
    QFAIL(e.what());
} catch (...) {
    QFAIL("Unknown exception in output test");
}

void OutputTest::conflict() try {
    Sandbox s;
    QString partial;
    {
        OutputTransaction tx(path(s.target), s.protectedPaths);
        partial = text(tx.partialPath());
        write(tx, "nowy wynik");
        tx.closeForVerification();
        tx.verify([](const fs::path& p) { return readPartial(p) == QByteArray("nowy wynik"); });
        putFile(s.target, "równoległy wynik");
        QVERIFY(fails([&] { tx.commit(); }));
    }
    QCOMPARE(readFile(s.target), QByteArray("równoległy wynik"));
    QVERIFY(!QFileInfo::exists(partial));
    s.intact();
} catch (const std::exception& e) {
    QFAIL(e.what());
} catch (...) {
    QFAIL("Unknown exception in output test");
}

void OutputTest::simultaneousCommit() try {
    Sandbox s;
    QString firstPartial,secondPartial;
    {
        OutputTransaction first(path(s.target),s.protectedPaths);
        OutputTransaction second(path(s.target),s.protectedPaths);
        firstPartial=text(first.partialPath()); secondPartial=text(second.partialPath());
        QVERIFY(firstPartial!=secondPartial);
        write(first,"pierwszy"); write(second,"drugi");
        first.closeForVerification(); second.closeForVerification();
        first.verify([](const fs::path&) { return true; });
        second.verify([](const fs::path&) { return true; });
        first.commit();
        QCOMPARE(readFile(s.target),QByteArray("pierwszy"));
        QVERIFY(fails([&] { second.commit(); }));
        QCOMPARE(readFile(s.target),QByteArray("pierwszy"));
        QVERIFY(!QFileInfo::exists(secondPartial));
    }
    QVERIFY(!QFileInfo::exists(firstPartial)); QVERIFY(!QFileInfo::exists(secondPartial));
    QCOMPARE(readFile(s.target),QByteArray("pierwszy")); s.intact();
} catch (const std::exception& e) {
    QFAIL(e.what());
} catch (...) {
    QFAIL("Unknown exception in output test");
}

void OutputTest::rollbackNameReuse() try {
    Sandbox s; QString partial;
    {
        OutputTransaction tx(path(s.target),s.protectedPaths);
        partial=text(tx.partialPath()); write(tx,"tymczasowy");
        tx.rollback(); QVERIFY(!QFileInfo::exists(partial));
        putFile(partial,"nowy cudzy plik");
        tx.rollback(); QCOMPARE(readFile(partial),QByteArray("nowy cudzy plik"));
    }
    QCOMPARE(readFile(partial),QByteArray("nowy cudzy plik"));
    QVERIFY(!QFileInfo::exists(s.target));
    s.intact({QFileInfo(partial).fileName()});
} catch (const std::exception& e) {
    QFAIL(e.what());
} catch (...) {
    QFAIL("Unknown exception in output test");
}

void OutputTest::externalMutation() try {
    for (int stage=0; stage<2; ++stage) {
        Sandbox s; QString partial;
        {
            OutputTransaction tx(path(s.target),s.protectedPaths);
            partial=text(tx.partialPath()); write(tx,"oryginalne-dane"); tx.closeForVerification();
            if (stage==1) tx.verify([](const fs::path&) { return true; });
            const HANDLE external=CreateFileW(path(partial).c_str(),GENERIC_WRITE,
                FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
            if (external==INVALID_HANDLE_VALUE) {
                const DWORD error=GetLastError(); qInfo() << "Zewnetrzny zapis zablokowany Windows:" << error << "etap" << stage;
                QVERIFY(error==ERROR_SHARING_VIOLATION || error==ERROR_ACCESS_DENIED);
                if (stage==0) tx.verify([](const fs::path&) { return true; });
                tx.commit(); QCOMPARE(readFile(s.target),QByteArray("oryginalne-dane"));
            } else {
                DWORD written=0; const BOOL ok=WriteFile(external,"X",1,&written,nullptr); CloseHandle(external);
                QVERIFY(ok); QCOMPARE(written,DWORD(1));
                const bool rejected=stage==0 ? fails([&] { tx.verify([](const fs::path&) { return true; }); })
                                             : fails([&] { tx.commit(); });
                QVERIFY2(rejected,"Zewnetrzna zmiana partial zostala przyjeta bez wykrycia");
                QVERIFY(!QFileInfo::exists(s.target));
            }
        }
        QVERIFY(!QFileInfo::exists(partial)); s.intact();
    }
} catch (const std::exception& e) {
    QFAIL(e.what());
} catch (...) {
    QFAIL("Unknown exception in output test");
}

void OutputTest::deniedDirectory() try {
    Sandbox s;
    const QString denied = s.dir + QStringLiteral("/odmowa");
    QVERIFY(QDir().mkdir(denied));
    DWORD restored = ERROR_INVALID_DATA;
    bool rejected = false;
    bool exact = false;
    DWORD createError = ERROR_SUCCESS;
    {
        DenyCreate acl(path(denied));
        const auto control = path(denied + QStringLiteral("/kontrola.tmp"));
        const HANDLE handle = CreateFileW(control.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) createError = GetLastError();
        else CloseHandle(handle); // An unexpected file is retained for diagnosis.
        rejected = fails([&] { OutputTransaction tx(path(denied + QStringLiteral("/wynik.mp4")), s.protectedPaths); });
        restored = acl.restore();
        exact = acl.restoredExactly();
    }
    qInfo().noquote() << "ACL katalog:" << denied << "CreateFile kod:" << createError << "odmowa transakcji:" << rejected << "przywrócenie:" << restored;
    QCOMPARE(restored, DWORD(ERROR_SUCCESS)); QVERIFY2(exact,"DACL po przywroceniu rozni sie od pierwotnej");
    QCOMPARE(createError, DWORD(ERROR_ACCESS_DENIED));
    QVERIFY(rejected);
    QVERIFY(QDir(denied).entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System).isEmpty());
    const auto restoredPath=path(denied+QStringLiteral("/dostep-po-przywroceniu.tmp"));
    const HANDLE restoredFile=CreateFileW(restoredPath.c_str(),GENERIC_WRITE,FILE_SHARE_READ,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    const DWORD restoredError=restoredFile==INVALID_HANDLE_VALUE ? GetLastError() : ERROR_SUCCESS;
    if (restoredFile!=INVALID_HANDLE_VALUE) CloseHandle(restoredFile);
    qInfo() << "Dostep po przywroceniu DACL, Windows:" << restoredError;
    QCOMPARE(restoredError,DWORD(ERROR_SUCCESS));
    s.intact();
} catch (const std::exception& e) {
    QFAIL(e.what());
} catch (...) {
    QFAIL("Unknown exception in output test");
}

QTEST_GUILESS_MAIN(OutputTest)
#include "tst_output.moc"
