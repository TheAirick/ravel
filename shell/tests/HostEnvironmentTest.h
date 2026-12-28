#pragma once

#include <QByteArray>
#include <QMap>
#include <QStringList>

namespace HostEnvironmentTest {

// RAV-58: off NixOS, ravel-portable points Mesa, libglvnd and the Vulkan loader at the Mesa it ships,
// for Ravel only (config/HostEnvironment.h). No program Ravel starts on the host may inherit those
// variables: a host app that loaded Nix's Mesa would mix two C libraries.
inline QStringList const kRavelOnlyGlVariables = {
    QStringLiteral("__EGL_VENDOR_LIBRARY_DIRS"),
    QStringLiteral("__EGL_EXTERNAL_PLATFORM_CONFIG_DIRS"),
    QStringLiteral("LIBVA_DRIVERS_PATH"),
    QStringLiteral("LIBGL_DRIVERS_PATH"),
    QStringLiteral("GBM_BACKENDS_PATH"),
    QStringLiteral("VK_DRIVER_FILES"),
    QStringLiteral("VK_ICD_FILENAMES"),
    QStringLiteral("VK_LOADER_LAYERS_DISABLE"),
};

inline QMap<QString, QString> parseEnvDump(QByteArray const& bytes)
{
    QMap<QString, QString> env;
    for (QByteArray const& line : bytes.split('\0')) {
        qsizetype const eq = line.indexOf('=');
        if (eq > 0)
            env.insert(QString::fromLocal8Bit(line.left(eq)), QString::fromLocal8Bit(line.mid(eq + 1)));
    }
    return env;
}

} // namespace HostEnvironmentTest
