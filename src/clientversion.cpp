// Copyright (c) 2012-2017 The Bitcoin Core developers
// Copyright (c) 2016-2018 The PIVX developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

#include "clientversion.h"

#include "tinyformat.h"


/**
 * Name of client reported in the 'version' message. Report the same name
 * for both agrariand and agrarian-qt, to make it harder for attackers to
 * target servers or GUI users specifically.
 */
const std::string CLIENT_NAME("Agrarian Core");

/**
 * A Git checkout can provide a tag or a commit/dirty suffix through build.h.
 * CI builds packages from an exported archive, where there is no Git checkout.
 * Use the configured version there; the artifact's BUILD-INFO.txt records the
 * full source commit separately.
 */

//! First, include build.h if requested
#ifdef HAVE_BUILD_INFO
#include "obj/build.h"
#endif

#ifndef BUILD_DATE
#define BUILD_DATE __DATE__ ", " __TIME__
#endif

const std::string CLIENT_DATE(BUILD_DATE);

static std::string FormatVersion(int nVersion)
{
    if (nVersion % 100 == 0)
        return strprintf("%d.%d.%d", nVersion / 1000000, (nVersion / 10000) % 100, (nVersion / 100) % 100);
    else
        return strprintf("%d.%d.%d.%d", nVersion / 1000000, (nVersion / 10000) % 100, (nVersion / 100) % 100, nVersion % 100);
}

#if defined(BUILD_DESC)
const std::string CLIENT_BUILD(BUILD_DESC);
#elif defined(BUILD_SUFFIX)
const std::string CLIENT_BUILD("v" + FormatVersion(CLIENT_VERSION) + "-" STRINGIZE(BUILD_SUFFIX));
#else
const std::string CLIENT_BUILD("v" + FormatVersion(CLIENT_VERSION) + (CLIENT_VERSION_IS_RELEASE ? "" : "-dev"));
#endif

std::string FormatFullVersion()
{
    return CLIENT_BUILD;
}

/** 
 * Format the subversion field according to BIP 14 spec (https://github.com/bitcoin/bips/blob/master/bip-0014.mediawiki) 
 */
std::string FormatSubVersion(const std::string& name, int nClientVersion, const std::vector<std::string>& comments)
{
    std::ostringstream ss;
    ss << "/";
    ss << name << ":" << FormatVersion(nClientVersion);
    if (!comments.empty()) {
        std::vector<std::string>::const_iterator it(comments.begin());
        ss << "(" << *it;
        for (++it; it != comments.end(); ++it)
            ss << "; " << *it;
        ss << ")";
    }
    ss << "/";
    return ss.str();
}
