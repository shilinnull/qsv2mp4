#include <QApplication>
#include <QSvgRenderer>
#include <QPainter>
#include <QImageWriter>
int main(int argc, char **argv) {
    QApplication app(argc, argv);
    QSvgRenderer svg(QStringLiteral("assets/logo.svg"));
    QImage img(256, 256, QImage::Format_ARGB32);
    img.fill(Qt::transparent);
    QPainter painter(&img);
    svg.render(&painter);
    painter.end();
    return !(svg.isValid() && img.save("assets/app.ico", "ICO"));
}
