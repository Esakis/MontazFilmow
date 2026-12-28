#include <QCoreApplication>
#include <QStandardPaths>
#include <cstdio>
int main(int argc,char** argv) {
 QCoreApplication app(argc,argv); QCoreApplication::setApplicationName(QString::fromUtf8("Monta\xc5\xbc Film\xc3\xb3w"));
 std::printf("local=%s\ncache=%s\n",qPrintable(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)),qPrintable(QStandardPaths::writableLocation(QStandardPaths::CacheLocation)));
}
