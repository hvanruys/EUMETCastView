/* ------------------------------------------------------------------
   This file is part of EUMETCastView.

   Copyright (C) 2018 Hugo Van Ruyskensvelde <hvanruys@tvvlaanderen.net>

   This program is released under the terms of the license contained
   in the file LICENSE.

   Some parts of the code (for the calculations of radiances and brightness temperatures)
   are taken from 'seviri_util'. (https://github.com/gmcgarragh/seviri_util)
   (Written by Greg McGarragh and Simon Proud)

   ------------------------------------------------------------------ */
#include <QApplication>
#include <QFuture>
#include <QtConcurrent>
//#include <iomanip>

#include "segmentlistgeostationary.h"
#include "qcompressor.h"
#include "pixgeoconversion.h"
#include "misc_util.h"
#include "rayleigh.h"
#include "landseamask.h"
#include "geocolor.h"
#include <QTimeZone>
#include "internal.h"

#include "qsun.h"
#include "qeci.h"
#include "qobserver.h"

#ifdef _WIN32
#include <hdf5.h>
#else
#include <hdf5/serial/hdf5.h>
#endif

// HDF5 2.0 maps H5Dread_chunk to H5Dread_chunk2, which also takes the size of
// the buffer; 1.x has only the five-argument form. bufSize must be the size of
// buf in bytes.
static herr_t readRawChunk(hid_t did, const hsize_t *offset, uint32_t *filters,
                           void *buf, size_t bufSize)
{
#if H5_VERSION_GE(2, 0, 0)
    return H5Dread_chunk(did, H5P_DEFAULT, offset, filters, buf, &bufSize);
#else
    Q_UNUSED(bufSize);
    return H5Dread_chunk(did, H5P_DEFAULT, offset, filters, buf);
#endif
}

#include <netcdf.h>
#include "charls.hpp"

#include "MSG_HRIT.h"
#include <QMutex>

#define ERR(e) {printf("Error: %s\n", nc_strerror(e));}

#ifndef CONC
#define CONC
#endif

#define BYTE_SWAP4(x) \
    (((x & 0xFF000000) >> 24) | \
    ((x & 0x00FF0000) >> 8)  | \
    ((x & 0x0000FF00) << 8)  | \
    ((x & 0x000000FF) << 24))

#define BYTE_SWAP2(x) \
    (((x & 0xFF00) >> 8) | \
    ((x & 0x00FF) << 8))

quint16 _htons(quint16 x) {
    if (QSysInfo::ByteOrder == QSysInfo::BigEndian) {
        return x;
    }
    else {
        return BYTE_SWAP2(x);
    }
}

quint16 _ntohs(quint16 x) {
    if (QSysInfo::ByteOrder == QSysInfo::BigEndian) {
        return x;
    }
    else {
        return BYTE_SWAP2(x);
    }
}

quint32 _htonl(quint32 x) {
    if (QSysInfo::ByteOrder == QSysInfo::BigEndian) {
        return x;
    }
    else {
        return BYTE_SWAP4(x);
    }
}

quint32 _ntohl(quint32 x) {
    if (QSysInfo::ByteOrder == QSysInfo::BigEndian) {
        return x;
    }
    else {
        return BYTE_SWAP4(x);
    }
}

extern Options opts;
extern SegmentImage *imageptrs;
extern gshhsData *gshhsdata;

/**
 * Full disc size of the FCI reference grid an L1c channel group is sampled on.
 *
 * The channel's own name says which grid it belongs to. HRFI names carry the
 * "_hr" suffix and sample one step finer than FDHSI : 0.5 km for its two solar
 * channels and 1 km for its two infrared ones, against FDHSI's 1 km and 2 km.
 * Within either product it is the solar channels - vis_ and nir_ - that get the
 * finer of the two grids.
 */
static int fciGridSize(const QString &group)
{
    bool solar = group.startsWith("vis_") || group.startsWith("nir_");

    if(group.endsWith("_hr"))
        return solar ? 22272 : 11136;

    return solar ? 11136 : 5568;
}

namespace {

/**
 * Load the land/sea mask, and report which shoreline file it came from.
 *
 * The mask prefers gshhsmask, which exists so it can be rasterised from a
 * denser shoreline than the globe overlay wants to draw. It falls back to
 * gshhsglobe1 when that is unset or absent - where it used to get its shoreline
 * from - so an installation carrying only the intermediate set keeps a mask
 * rather than losing it to a filename it never had.
 *
 * The file has to be checked before loading rather than after: LandSeaMask::load
 * deliberately remembers a failure, so a second call with a better path would
 * not rebuild.
 *
 * Same resolution rule as gshhsdata.cpp for where the data lives - packaged as
 * an AppImage the shoreline sits under APPDIR rather than the working
 * directory, and an unset path has to stay unset rather than becoming the
 * AppDir itself.
 */
bool loadShorelineMask(QString *usedFile)
{
    auto resolve = [](const QString &p) {
        return (p.isEmpty() || opts.appdir_env.isEmpty()) ? p
                                                          : opts.appdir_env + "/" + p;
    };

    QString file = resolve(opts.gshhsmask);
    if (file.isEmpty() || !QFileInfo::exists(file))
        file = resolve(opts.gshhsglobe1);

    if (usedFile)
        *usedFile = file;

    const QByteArray path = file.toLocal8Bit();
    return LandSeaMask::load(path.constData());
}

} // namespace

// Meteosat
// Height = 3712 / 8 = 464 Width = 3712
// Height = 11136 / 24 = 464 Width = 7502
// Electro_n1
// Height = 2784 / 6 = 464 Width = 2784



void SegmentListGeostationary::doComposeGeostationaryHDFInThread(SegmentListGeostationary *sm, QStringList filelist, QVector<QString> spectrumvector, QVector<bool> inversevector)
{
    sm->ComposeSegmentImageHDFInThread(filelist, spectrumvector, inversevector);
}

void SegmentListGeostationary::doComposeGeostationarynetCDFInThread(SegmentListGeostationary *sm) //, QStringList strlist, QVector<QString> spectrumvector, QVector<bool> inversevector, int histogrammethod)
{
    sm->ComposeSegmentImagenetCDFInThread(); //strlist, spectrumvector, inversevector, histogrammethod);
}

void SegmentListGeostationary::doComposeGeostationarynetCDFMTGInThread(SegmentListGeostationary *sm) //, QStringList strlist, QVector<QString> spectrumvector, QVector<bool> inversevector, int histogrammethod)
{
    sm->ComposeSegmentImagenetCDFMTGInThreadConcurrent();  //Concurrent : ComposeSegmentImagenetCDFMTGInThreadConcurrent() ; Serial : ComposeSegmentImagenetCDFMTGInThreadSerial()
}                                                 //             ComposeSegmentImagenetCDFMTGInThread1()

void SegmentListGeostationary::doComposeGeostationaryXRITMSGInThread(SegmentListGeostationary *sm) //, QStringList strlist, QVector<QString> spectrumvector, QVector<bool> inversevector, int histogrammethod)
{
    sm->ComposeSegmentImageXRITMSGInThreadConcurrent();
}

void SegmentListGeostationary::doComposeGeoRGBRecipe(SegmentListGeostationary *sm, int recipe)
{
    sm->ComposeGeoRGBRecipeInThread(recipe);
}

void SegmentListGeostationary::doComposeGeoRGBRecipeMTG(SegmentListGeostationary *sm, int recipe)
{
    sm->ComposeGeoRGBRecipeMTGInThread(recipe);
}

SegmentListGeostationary::SegmentListGeostationary(QObject *parent, int geoindex) :
    QObject(parent)
{

    qDebug() << QString("in constructor SegmentListGeostationary");

    this->geoindex = geoindex;

    for(int i = 0; i < 3; i++)
    {
        this->stat_min[i] = 0;
        this->stat_max[i] = 0;

    }
    kindofimage = "VIS_IR";

    COFF = opts.geosatellites.at(geoindex).coff;
    LOFF = opts.geosatellites.at(geoindex).loff;
    CFAC = opts.geosatellites.at(geoindex).cfac;
    LFAC = opts.geosatellites.at(geoindex).lfac;


    areatype = 0;
    this->bActiveSegmentList = false;
    this->bisRSS = false;
    this->SetupContrastStretch( 0, 0, 1023, 255);

    //    nbr_lines_MTG << 278 << 278 << 279 << 278 << 279 << 278 << 278 << 279 << 278 << 279;
    //    nbr_lines_MTG << 278 << 278 << 279 << 278 << 279 << 278 << 278 << 279 << 278 << 279;
    //    nbr_lines_MTG << 278 << 278 << 279 << 278 << 279 << 298 << 298 << 300 << 277 << 258;
    //    nbr_lines_MTG << 258 << 259 << 279 << 278 << 279 << 278 << 278 << 279 << 278 << 279;

}

eGeoSatellite SegmentListGeostationary::getGeoSatellite()
{
    return m_GeoSatellite;
}

QString SegmentListGeostationary::getSeviribandfromChannel(int channel)
{
    //VIS006 1
    //VIS008 2
    //IR_016 3
    //IR_039 4
    //WV_062 5
    //WV_073 6
    //IR_087 7
    //IR_097 8
    //IR_108 9
    //IR_120 10
    //IR_134 11


    if(channel == 1)
        return "VIS006";
    else if(channel == 2)
        return "VIS008";
    else if(channel == 3)
        return "IR_016";
    else if(channel == 4)
        return "IR_039";
    else if(channel == 5)
        return "WV_062";
    else if(channel == 6)
        return "WV_073";
    else if(channel == 7)
        return "IR_087";
    else if(channel == 8)
        return "IR_097";
    else if(channel == 9)
        return "IR_108";
    else if(channel == 10)
        return "IR_120";
    else if(channel == 11)
        return "IR_134";
    else
        return "unkwnown";
}

void SegmentListGeostationary::setGeoSatellite(int geoindex)
{
    this->geoindex = geoindex;
    str_GeoSatellite = opts.geosatellites.at(geoindex).shortname;

    if(str_GeoSatellite == "MET_11")
    {
        this->m_GeoSatellite = eGeoSatellite::MET_11;
    }
    else if(str_GeoSatellite == "MET_10")
    {
        this->m_GeoSatellite = eGeoSatellite::MET_10;
    }
    else if(str_GeoSatellite == "MET_9")
    {
        this->m_GeoSatellite = eGeoSatellite::MET_9;
    }
    // else if(str_GeoSatellite == "MET_8")
    // {
    //     this->m_GeoSatellite = eGeoSatellite::MET_8;
    // }
    else if(str_GeoSatellite == "GOMS3")
    {
        this->m_GeoSatellite = eGeoSatellite::GOMS3;
    }
    else if(str_GeoSatellite == "FY2H")
    {
        this->m_GeoSatellite = eGeoSatellite::FY2H;
    }
    else if(str_GeoSatellite == "FY2G")
    {
        this->m_GeoSatellite = eGeoSatellite::FY2G;
    }
    else if(str_GeoSatellite == "GOES_18")
    {
        this->m_GeoSatellite = eGeoSatellite::GOES_18;
    }
    else if(str_GeoSatellite == "GOES_19")
    {
        this->m_GeoSatellite = eGeoSatellite::GOES_19;
    }
    else if(str_GeoSatellite == "H9")
    {
        this->m_GeoSatellite = eGeoSatellite::H9;
    }
    else if(str_GeoSatellite == "MET_12")
    {
        this->m_GeoSatellite = eGeoSatellite::MET_12;
    }
    else if(str_GeoSatellite == "MET_12_HRFI")
    {
        this->m_GeoSatellite = eGeoSatellite::MET_12_HRFI;
    }
}

void SegmentListGeostationary::getFilenameParameters(QFileInfo fileinfo, QString *filespectrum, QString *filedate, int *filesequence, int *channelindex)
{

    //qDebug() << "SegmentListGeostationary::getFilenameParameters at geoindex = " << geoindex;

    int index = opts.geosatellites.at(geoindex).indexspectrumhrv;
    int length = opts.geosatellites.at(geoindex).spectrumhrv.length();
    QString spectrum = fileinfo.fileName().mid(index, length);
    if(spectrum.length() > 0 && spectrum == opts.geosatellites.at(geoindex).spectrumhrv)
    {
        *filespectrum = spectrum;
        *filedate = fileinfo.fileName().mid(opts.geosatellites.at(geoindex).indexdatehrv, opts.geosatellites.at(geoindex).lengthdatehrv);
        *filesequence = fileinfo.fileName().mid(opts.geosatellites.at(geoindex).indexfilenbrhrv, opts.geosatellites.at(geoindex).lengthfilenbrhrv).toInt()-1;
    }
    else
    {
        for(int i = 0; i < opts.geosatellites.at(geoindex).spectrumlist.count(); i++)
        {
            spectrum = fileinfo.fileName().mid(opts.geosatellites.at(geoindex).indexspectrum, opts.geosatellites.at(geoindex).spectrumlist.at(i).length());
            if(spectrum.length() > 0 && spectrum == opts.geosatellites.at(geoindex).spectrumlist.at(i))
            {
                *filespectrum = spectrum;
                *filedate = fileinfo.fileName().mid(opts.geosatellites.at(geoindex).indexdate, opts.geosatellites.at(geoindex).lengthdate);
                *filesequence = fileinfo.fileName().mid(opts.geosatellites.at(geoindex).indexfilenbr, opts.geosatellites.at(geoindex).lengthfilenbr).toInt()-1;
                break;
            }
        }
    }

    if( *filespectrum  == "HRV")
    {
        *channelindex = 0;
    }
    else if( spectrumvector.at(1) == "" && spectrumvector.at(2) == "")
    {
        *channelindex = 0;
    }
    else
    {
        if(spectrumvector.at(0) == *filespectrum)
        {
            *channelindex = 0;
        }
        else if(spectrumvector.at(1) == *filespectrum)
        {
            *channelindex = 1;
        }
        else if(spectrumvector.at(2) == *filespectrum)
        {
            *channelindex = 2;
        }
    }


}

void SegmentListGeostationary::getFilenameParameters(QString file, QString *filespectrum, QString *filedate, int *filesequence, int *channelindex)
{


    int index = opts.geosatellites.at(geoindex).indexspectrumhrv;
    int length = opts.geosatellites.at(geoindex).spectrumhrv.length();
    QString spectrum = file.mid(index, length);
    if(spectrum.length() > 0 && spectrum == opts.geosatellites.at(geoindex).spectrumhrv)
    {
        *filespectrum = spectrum;
        *filedate = file.mid(opts.geosatellites.at(geoindex).indexdatehrv, opts.geosatellites.at(geoindex).lengthdatehrv);
        *filesequence = file.mid(opts.geosatellites.at(geoindex).indexfilenbrhrv, opts.geosatellites.at(geoindex).lengthfilenbrhrv).toInt()-1;
    }
    else
    {
        for(int i = 0; i < opts.geosatellites.at(geoindex).spectrumlist.count(); i++)
        {
            spectrum = file.mid(opts.geosatellites.at(geoindex).indexspectrum, opts.geosatellites.at(geoindex).spectrumlist.at(i).length());
            if(spectrum.length() > 0 && spectrum == opts.geosatellites.at(geoindex).spectrumlist.at(i))
            {
                *filespectrum = spectrum;
                *filedate = file.mid(opts.geosatellites.at(geoindex).indexdate, opts.geosatellites.at(geoindex).lengthdate);
                *filesequence = file.mid(opts.geosatellites.at(geoindex).indexfilenbr, opts.geosatellites.at(geoindex).lengthfilenbr).toInt()-1;
                break;
            }
        }
    }

    this->filedatestring = *filedate;

    if( *filespectrum  == "HRV")
    {
        *channelindex = 0;
    }
    else if( spectrumvector.at(1) == "" && spectrumvector.at(2) == "")
    {
        *channelindex = 0;
    }
    else
    {
        if(spectrumvector.at(0) == *filespectrum)
        {
            *channelindex = 0;
        }
        else if(spectrumvector.at(1) == *filespectrum)
        {
            *channelindex = 1;
        }
        else if(spectrumvector.at(2) == *filespectrum)
        {
            *channelindex = 2;
        }
        else if(spectrumvector.at(3) == *filespectrum)
        {
            *channelindex = 3;
        }
    }

    //qDebug() << "SegmentListGeostationary::getFilenameParameters at geoindex = "
    //         << geoindex << " channelindex = " << *channelindex << " date = " << *filedate;

}


bool SegmentListGeostationary::ComposeImageHDFInThread(QStringList strlist, QVector<QString> spectrumvector, QVector<bool> inversevector)
{

    //"Z_SATE_C_BABJ_20150809101500_O_FY2E_FDI_IR1_001_NOM.HDF.gz"
    qDebug() << QString("SegmentListGeostationary::ComposeImageHDFInThread spectrumvector = %1 %2 %3").arg(spectrumvector.at(0)).arg(spectrumvector.at(1)).arg(spectrumvector.at(2));

    QApplication::setOverrideCursor(( Qt::WaitCursor));
    QFuture<void> future = QtConcurrent::run(doComposeGeostationaryHDFInThread, this, strlist, spectrumvector, inversevector);
    return true;
}

void SegmentListGeostationary::setThreadParametersnetCDF(QStringList strlist, QVector<QString> spectrumvector, QVector<bool> inversevector, int histogrammethod, bool pseudocolor)
{
    this->segmentfilelist = strlist;
    this->segmentfilelisthrv = QStringList();
    this->spectrumvector = spectrumvector;
    this->inversevector = inversevector;
    this->histogrammethod = histogrammethod;
    this->pseudocolor = pseudocolor;

}

void SegmentListGeostationary::setThreadParametersXRIT(QStringList strlistvis_ir, QStringList strlisthvr, QVector<QString> spectrumvector, QVector<bool> inversevector, int histogrammethod)
{
    this->segmentfilelist = strlistvis_ir;
    this->segmentfilelisthrv = strlisthvr;
    this->spectrumvector = spectrumvector;
    this->inversevector = inversevector;
    this->histogrammethod = histogrammethod;
    this->pseudocolor = false;

}

bool SegmentListGeostationary::ComposeImagenetCDFInThread(QStringList strlist, QVector<QString> spectrumvector, QVector<bool> inversevector, int histogrammethod, bool pseudocolor)
{

    qDebug() << QString("SegmentListGeostationary::ComposeImagenetCDFInThread spectrumvector = %2 %3 %4").arg(spectrumvector.at(0)).arg(spectrumvector.at(1)).arg(spectrumvector.at(2));

    setThreadParametersnetCDF(strlist, spectrumvector, inversevector, histogrammethod, pseudocolor);
    QFuture<void> future = QtConcurrent::run(doComposeGeostationarynetCDFInThread, this); //, strlist, spectrumvector, inversevector, histogrammethod);
    return true;
}

bool SegmentListGeostationary::ComposeImagenetCDFMTGInThread()  //QStringList strlist, QVector<QString> spectrumvector, QVector<bool> inversevector, int histogrammethod, bool pseudocolor)
{
    //qDebug() << QString("SegmentListGeostationary::ComposeImagenetCDFMTGInThread spectrumvector = %1 %2 %3 %4")
    //            .arg(spectrumvector.at(0)).arg(spectrumvector.at(1)).arg(spectrumvector.at(2)).arg(spectrumvector.at(3));

    //    for(int i = 0; i < strlist.length(); i++)
    //        qDebug() << i << " " << strlist.at(i);

    QApplication::setOverrideCursor(( Qt::WaitCursor));
    QFuture<void> future = QtConcurrent::run(doComposeGeostationarynetCDFMTGInThread, this);
    return true;
}

bool SegmentListGeostationary::ComposeImageXRITMSGInThread(QStringList strlistVIS_IR, QStringList strlistHVR, QVector<QString> spectrumvector, QVector<bool> inversevector, int histogrammethod)
{
    qDebug() << QString("SegmentListGeostationary::ComposeImageXRITMSGInThread spectrumvector = %1 %2 %3 %4").arg(spectrumvector.at(0))
                .arg(spectrumvector.at(1)).arg(spectrumvector.at(2)).arg(spectrumvector.at(3));

    setThreadParametersXRIT(strlistVIS_IR, strlistHVR, spectrumvector, inversevector, histogrammethod);
    QFuture<void> future = QtConcurrent::run(doComposeGeostationaryXRITMSGInThread, this);
    return true;
}

/*
bool SegmentListGeostationary::ComposeImageHDFSerial(QFileInfo fileinfo, QVector<QString> spectrumvector, QVector<bool> inversevector)
{

    int filesequence = 1;
    QString filespectrum = fileinfo.fileName().mid(40, 3);
    QString filedate = fileinfo.fileName().mid(14, 12);

    qDebug() << QString("SegmentListGeostationary::ComposeImageHDFSerial filePath = %1").arg(fileinfo.filePath());
    qDebug() << QString("SegmentListGeostationary::ComposeImageHDFSerial spectrumvector = %1 %2 %3").arg(spectrumvector.at(0)).arg(spectrumvector.at(1)).arg(spectrumvector.at(2));
    qDebug() << QString("SegmentListGeostationary::ComposeImageHDFSerial kindofimage = %1").arg(kindofimage);

    if(kindofimage == "VIS_IR" || kindofimage == "VIS_IR Color")
    {

        if( spectrumvector.at(1) == "" && spectrumvector.at(2) == "")
        {
            this->ComposeSegmentImageHDF(fileinfo.filePath(), 0, spectrumvector, inversevector);
        }
        else
        {
            if(spectrumvector.at(0) == filespectrum)
            {
                this->ComposeSegmentImageHDF(fileinfo.filePath(), 0, spectrumvector, inversevector);
            }
            else if(spectrumvector.at(1) == filespectrum)
            {
                this->ComposeSegmentImageHDF(fileinfo.filePath(), 1, spectrumvector, inversevector);
            }
            else if(spectrumvector.at(2) == filespectrum)
            {
                this->ComposeSegmentImageHDF(fileinfo.filePath(), 2, spectrumvector, inversevector);
            }
        }
    } else if(kindofimage == "HRV")
    {
        this->ComposeSegmentImageHDF(fileinfo.filePath(), 0, spectrumvector, inversevector);
    }

    return true;
}
*/




//void SegmentListGeostationary::ComposeSegmentImageXRITHimawari( QString filepath, int channelindex, QVector<QString> spectrumvector, QVector<bool> inversevector )
//{
//    //IMG_DK01B04_201510090000_001.bz2
//    //012345678901234567890123456789

//    MSG_header *header;
//    MSG_data *msgdat;
//    int     nBuf;
//    char    buf[ 32768 ];
//    BZFILE* bzfile;
//    int     bzerror;

//    qDebug() << QString("-------> SegmentListGeostationary::ComposeSegmentImageHimawari() %1").arg(filepath);

//    header = new MSG_header();
//    msgdat = new MSG_data();


//    QFile filein(filepath);
//    QFileInfo fileinfo(filein);
//    QString basename = fileinfo.baseName();


//    int filesequence = fileinfo.fileName().mid(25, 3).toInt()-1;
//    QString filespectrum = fileinfo.fileName().mid(8, 3);
//    QString filedate = fileinfo.fileName().mid(12, 11) + "0";

//    QFile fileout(basename);
//    fileout.open(QIODevice::WriteOnly);
//    QDataStream streamout(&fileout);


//    if((bzfile = BZ2_bzopen(fileinfo.absoluteFilePath().toLatin1(),"rb"))==NULL)
//    {
//        qDebug() << "error in BZ2_bzopen";
//    }

//    bzerror = BZ_OK;
//    while ( bzerror == BZ_OK )
//    {
//        nBuf = BZ2_bzRead ( &bzerror, bzfile, buf, 32768 );
//        if ( bzerror == BZ_OK || bzerror == BZ_STREAM_END)
//        {
//            streamout.writeRawData(buf, nBuf);
//        }
//    }

//    BZ2_bzclose ( bzfile );

//    fileout.close();

//    //QByteArray ba = basename.toLatin1();
//    //const char *c_segname = ba.data();

//    std::ifstream hrit(basename.toStdString(), (std::ios::binary | std::ios::in) );
//    if (hrit.fail())
//    {
//        std::cerr << "Cannot open input Himawari file "
//                  << filepath.toStdString() << std::endl;
//        return;
//    }

//    header->read_from(hrit);
//    msgdat->read_from_himawari(hrit, *header);
//    hrit.close();

//    if (header->segment_id->data_field_format == MSG_NO_FORMAT)
//    {
//        qDebug() << "Product dumped in binary format.";
//        return;
//    }

//    int planned_end_segment = 10;

//    int npix = number_of_columns = header->image_structure->number_of_columns;
//    int nlin = number_of_lines = header->image_structure->number_of_lines;
//    size_t npixperseg = number_of_columns*number_of_lines;

//    qDebug() << QString("---->[%1] SegmentListGeostationary::ComposeSegmentImageXRITHimawari() planned end = %2 npix = %3 nlin = %4 filesequence = %5 channelindex = %6").arg(kindofimage).arg(planned_end_segment).arg(number_of_columns).arg(number_of_lines).arg(filesequence).arg(channelindex);

//    MSG_SAMPLE *pixels = new MSG_SAMPLE[npixperseg];
//    memset(pixels, 0, npixperseg*sizeof(MSG_SAMPLE));
//    memcpy(pixels, msgdat->image->data, npixperseg*sizeof(MSG_SAMPLE));

//    for(int i = 0; i < npixperseg; i++)
//        pixels[i] =  BYTE_SWAP2(pixels[i]);

//    QImage *im;
//    im = imageptrs->ptrimageGeostationary;

//    quint16 c;

//    if(channelindex == 0)
//    {
//        imageptrs->ptrRed[filesequence] = new quint16[number_of_lines * number_of_columns];
//        memset(imageptrs->ptrRed[filesequence], 0, number_of_lines * number_of_columns *sizeof(quint16));
//    }
//    else if(channelindex == 1)
//    {
//        imageptrs->ptrGreen[filesequence] = new quint16[number_of_lines * number_of_columns];
//        memset(imageptrs->ptrGreen[filesequence], 0, number_of_lines * number_of_columns *sizeof(quint16));
//    }
//    else if(channelindex == 2)
//    {
//        imageptrs->ptrBlue[filesequence] = new quint16[number_of_lines * number_of_columns];
//        memset(imageptrs->ptrBlue[filesequence], 0, number_of_lines * number_of_columns *sizeof(quint16));
//    }

//    quint16 maxpic = 0;
//    quint16 minpic = 65535;

//    for(int line = 0; line < nlin; line++)
//    {
//        for (int pixelx = 0 ; pixelx < npix; pixelx++)
//        {
//            c = *(pixels + line * npix + pixelx);
//            if(maxpic < c)
//                maxpic = c;
//            if(minpic > c)
//                minpic = c;
//            if(channelindex == 0)
//                *(imageptrs->ptrRed[filesequence] + line * npix + pixelx) = c;
//            else if(channelindex == 1)
//                *(imageptrs->ptrGreen[filesequence] + line * npix + pixelx) = c;
//            else if(channelindex == 2)
//                *(imageptrs->ptrBlue[filesequence] + line * npix + pixelx) = c;

//        }
//    }


//    if(allVIS_IRSegmentsReceived())
//    {
//        ComposeVISIRHimawari();
//        emit signalcomposefinished(kindofimage, geoindex);
//    }

//    delete header;
//    delete msgdat;
//    delete [] pixels;


//}

/*
void SegmentListGeostationary::recalcHimawari()
{
    QRgb *row_col;
    int r, g, b;
    QImage *im;
    im = imageptrs->ptrimageGeostationary;

    quint32 totminred = 0;
    quint32 totmaxred = 0;
    quint32 totmingreen = 0;
    quint32 totmaxgreen = 0;
    quint32 totminblue = 0;
    quint32 totmaxblue = 0;

    for(int i = 0; i < 10; i++)
    {
        totminred += minvalueRed[i];
        totmaxred += maxvalueRed[i];
        totmingreen += minvalueGreen[i];
        totmaxgreen += maxvalueGreen[i];
        totminblue += minvalueBlue[i];
        totmaxblue += maxvalueBlue[i];
        qDebug() << QString("minred = %1 maxred = %2 i = %3").arg(minvalueRed[i]).arg(maxvalueRed[i]).arg(i);
        qDebug() << QString("mingreen = %1 maxgreen = %2 i = %3").arg(minvalueGreen[i]).arg(maxvalueGreen[i]).arg(i);
        qDebug() << QString("minblue = %1 maxblue = %2  i = %3").arg(minvalueBlue[i]).arg(maxvalueBlue[i]).arg(i);

    }

    totminred /= 10;
    totmaxred /= 10;
    totmingreen /= 10;
    totmaxgreen /= 10;
    totminblue /= 10;
    totmaxblue /= 10;

    qDebug() << QString("totminred = %1 totmaxred = %2").arg(totminred).arg(totmaxred);
    qDebug() << QString("totmingreen = %1 totmaxgreen = %2").arg(totmingreen).arg(totmaxgreen);
    qDebug() << QString("totminblue = %1 totmaxblue = %2").arg(totminblue).arg(totmaxblue);

    int nlin = 550;
    int npix = 5500;
    quint16 c;

    quint32 valcontrastred;
    quint32 valcontrastgreen;
    quint32 valcontrastblue;

    for(int filesequence = 0; filesequence < 10; filesequence++)
    {
        for(int line = 0; line < nlin; line++)
        {
            row_col = (QRgb*)im->scanLine(nlin * filesequence + line);
            for (int pixelx = 0 ; pixelx < npix; pixelx++)
            {

                if(kindofimage == "VIS_IR Color")
                {
                    this->SetupContrastStretch( totminred, 0, totmaxred, 255);
                    c = *(imageptrs->ptrRed[filesequence] + line * npix + pixelx);
                    valcontrastred = ContrastStretch(c);

                    this->SetupContrastStretch( totmingreen, 0, totmaxgreen, 255);
                    c = *(imageptrs->ptrGreen[filesequence] + line * npix + pixelx);
                    valcontrastgreen = ContrastStretch(c);

                    this->SetupContrastStretch( totminblue, 0, totmaxblue, 255);
                    c = *(imageptrs->ptrBlue[filesequence] + line * npix + pixelx);
                    valcontrastblue = ContrastStretch(c);

                    r = quint8(valcontrastred);
                    g = quint8(valcontrastgreen);
                    b = quint8(valcontrastblue);
                    row_col[pixelx] = qRgb(r,g,b);
                }
                else if( kindofimage == "VIS_IR")
                {
                    this->SetupContrastStretch( totminred, 0, totmaxred, 255);
                    c = *(imageptrs->ptrRed[filesequence] + line * npix + pixelx);
                    valcontrastred = ContrastStretch(c);

                    r = quint8(valcontrastred);
                    g = quint8(valcontrastred);
                    b = quint8(valcontrastred);
                    row_col[pixelx] = qRgb(r,g,b);
                }
            }
        }
    }


}
*/
/*
void SegmentListGeostationary::ComposeSegmentImageHDF( QFileInfo fileinfo, int channelindex, QVector<QString> spectrumvector, QVector<bool> inversevector )
{

    double gamma = opts.meteosatgamma;
    quint16 valgamma;
    quint8 valcontrast;
    double gammafactor = 1023 / pow(1023, gamma);
    QRgb *row_col;
    quint16 c;
    QRgb pix;
    int r,g, b;

    QImage *im;
    QString outfilename;

    im = imageptrs->ptrimageGeostationary;

    {
        QFile inFile(fileinfo.filePath());
        inFile.open(QIODevice::ReadOnly);
        QByteArray compressed = inFile.readAll();

        QByteArray decompressed;
        outfilename = fileinfo.fileName().mid(0, fileinfo.fileName().length()-3);

        QFile outfile(outfilename);
        if(QCompressor::gzipDecompress(compressed, decompressed))
        {
            outfile.open(QIODevice::WriteOnly);
            QDataStream out(&outfile);
            out.writeRawData(decompressed.constData(), decompressed.length());
        }
        else
            qDebug() << "-----> gzipDecompress failed !";
    }

    qDebug() << "fileinfo.filepath = " << fileinfo.filePath();
    qDebug() << "outfilename = " << outfilename;

    QString DatasetName;


    if(kindofimage == "VIS_IR")
    {
        imageptrs->ptrRed[0] = new quint16[2288 * 2288];
        memset(imageptrs->ptrRed[0], 0, 2288 * 2288 * sizeof(quint16));
        DatasetName = "/NOMChannel" + spectrumvector.at(0);
    }
    else if(kindofimage == "VIS_IR Color")
    {
        if(channelindex == 0)
        {
            imageptrs->ptrRed[0] = new quint16[2288 * 2288];
            memset(imageptrs->ptrRed[0], 0, 2288 * 2288 * sizeof(quint16));
            DatasetName = "/NOMChannel" + spectrumvector.at(0);
        }
        else if(channelindex == 1)
        {
            imageptrs->ptrGreen[0] = new quint16[2288 * 2288];
            memset(imageptrs->ptrGreen[0], 0, 2288 * 2288 * sizeof(quint16));
            DatasetName = "/NOMChannel" + spectrumvector.at(1);
        }
        else if(channelindex == 2)
        {
            imageptrs->ptrBlue[0] = new quint16[2288 * 2288];
            memset(imageptrs->ptrBlue[0], 0, 2288 * 2288 * sizeof(quint16));
            DatasetName = "/NOMChannel" + spectrumvector.at(2);
        }
    } else if(kindofimage == "HRV")
    {
        imageptrs->ptrRed[0] = new quint16[9152 * 9152];
        memset(imageptrs->ptrRed[0], 0, 9152 * 9152 * sizeof(quint16));
        DatasetName = "/NOMChannelVIS1KM";
    }


    qDebug() << "channelindex = " << channelindex  << " datasetname = " << DatasetName;

    hid_t   h5_file_id, nomfileinfo_id, nomchannel_id;
    herr_t  h5_status;

    if( (h5_file_id = H5Fopen(outfilename.toLatin1(), H5F_ACC_RDONLY, H5P_DEFAULT)) < 0)
        qDebug() << "File " << outfilename << " not open !!";


    if( (nomfileinfo_id = H5Dopen2(h5_file_id, "/NomFileInfo", H5P_DEFAULT)) < 0)
        qDebug() << "/NomFileInfo does not exist";
    else
        qDebug() << "Dataset '/NomFileInfo' is open";

    if( (nomchannel_id = H5Dopen2(h5_file_id, DatasetName.toLatin1(), H5P_DEFAULT)) < 0)
        qDebug() << DatasetName + " does not exist";
    else
        qDebug() << "Dataset '" << DatasetName << "' is open";

    if(kindofimage == "VIS_IR")
    {
        if((h5_status = H5Dread (nomchannel_id, H5T_NATIVE_INT16_g, H5S_ALL, H5S_ALL,
                                 H5P_DEFAULT, imageptrs->ptrRed[0])) < 0)
            qDebug() << "Unable to read NOMChannel" << spectrumvector.at(0) << " dataset";
    }
    else if(kindofimage == "VIS_IR Color")
    {
        if(channelindex == 0)
        {
            if((h5_status = H5Dread (nomchannel_id, H5T_NATIVE_INT16_g, H5S_ALL, H5S_ALL,
                                     H5P_DEFAULT, imageptrs->ptrRed[0])) < 0)
                qDebug() << "Unable to read NOMChannel" << spectrumvector.at(0) << " dataset";
        } else if(channelindex == 1)
        {
            if((h5_status = H5Dread (nomchannel_id, H5T_NATIVE_INT16_g, H5S_ALL, H5S_ALL,
                                     H5P_DEFAULT, imageptrs->ptrGreen[0])) < 0)
                qDebug() << "Unable to read NOMChannel" << spectrumvector.at(1) << " dataset";
        } else if(channelindex == 2)
        {
            if((h5_status = H5Dread (nomchannel_id, H5T_NATIVE_INT16_g, H5S_ALL, H5S_ALL,
                                     H5P_DEFAULT, imageptrs->ptrBlue[0])) < 0)
                qDebug() << "Unable to read NOMChannel" << spectrumvector.at(2) << " dataset";
        }
    } else if(kindofimage == "HRV")
    {
        if((h5_status = H5Dread (nomchannel_id, H5T_NATIVE_INT16_g, H5S_ALL, H5S_ALL,
                                 H5P_DEFAULT, imageptrs->ptrRed[0])) < 0)
            qDebug() << "Unable to read NOMChannel" << spectrumvector.at(0) << " dataset";
    }


    quint16 stat_min;
    quint16 stat_max;

    if(kindofimage == "VIS_IR")
        CalculateMinMax(2288, 2288, imageptrs->ptrRed[0], stat_min, stat_max);
    else if(kindofimage == "VIS_IR Color")
    {
        if(channelindex == 0)
            CalculateMinMax(2288, 2288, imageptrs->ptrRed[0], stat_min, stat_max);
        else if(channelindex == 1)
            CalculateMinMax(2288, 2288, imageptrs->ptrGreen[0], stat_min, stat_max);
        else if(channelindex == 2)
            CalculateMinMax(2288, 2288, imageptrs->ptrBlue[0], stat_min, stat_max);

    } else if(kindofimage == "HRV")
    {
        CalculateMinMax(9152, 9152, imageptrs->ptrRed[0], stat_min, stat_max);
    }

    qDebug() << QString("stat min = %1 stat max = %2").arg(stat_min).arg(stat_max);
    this->SetupContrastStretch( stat_min, 0, stat_max+1, 255);

    g_mutex.lock();

    int nlin, npix;

    if(kindofimage == "VIS_IR" || kindofimage == "VIS_IR Color")
    {
        nlin = 2288;
        npix = 2288;
    } else if(kindofimage == "HRV")
    {
        nlin = 9152;
        npix = 9152;
    }

    for(int line = 0; line < nlin; line++)
    {

        row_col = (QRgb*)im->scanLine(line);

        for (int pixelx = 0 ; pixelx < npix; pixelx++)
        {
            if(kindofimage == "VIS_IR Color")
            {
                if(channelindex == 0)
                    c = *(imageptrs->ptrRed[0] + line * npix + pixelx);
                else if(channelindex == 1)
                    c = *(imageptrs->ptrGreen[0] + line * npix + pixelx);
                else if(channelindex == 2)
                    c = *(imageptrs->ptrBlue[0] + line * npix + pixelx);

            }
            else if(kindofimage == "VIS_IR")
                c = *(imageptrs->ptrRed[0] + line * npix + pixelx);
            else if(kindofimage == "HRV")
                c = *(imageptrs->ptrRed[0] + line * npix + pixelx);

            if( c >= 65528 || c == 0 )
                valcontrast = 0;
            else
                valcontrast = ContrastStretch(c);


            if(kindofimage == "VIS_IR Color")
            {
                pix = row_col[pixelx];

                if(channelindex == 2)
                {
                    if(inversevector[2])
                        valcontrast = 255 - valcontrast;
                    r = qRed(pix);
                    g = qGreen(pix);
                    b = quint8(valcontrast);
                }
                else if(channelindex == 1)
                {
                    if(inversevector[1])
                        valcontrast = 255 - valcontrast;
                    r = qRed(pix);
                    g = quint8(valcontrast);
                    b = qBlue(pix);
                }
                else if(channelindex == 0)
                {
                    if(inversevector[0])
                        valcontrast = 255 - valcontrast;
                    r = quint8(valcontrast);
                    g = qGreen(pix);
                    b = qBlue(pix);
                }
                row_col[pixelx] = qRgb(r,g,b);

            }
            else if( kindofimage == "VIS_IR" || kindofimage == "HRV")
            {
                if(inversevector[0])
                    valcontrast = 255 - valcontrast;

                r = quint8(valcontrast);
                g = quint8(valcontrast);
                b = quint8(valcontrast);
                row_col[pixelx] = qRgb(r,g,b);

            }
        }
    }


    if(m_GeoSatellite == FY2E || m_GeoSatellite == FY2G)
    {
        this->issegmentcomposedMono[0] = true;
    }

    g_mutex.unlock();

    H5Dclose(nomfileinfo_id);
    H5Dclose(nomchannel_id);
    H5Fclose(h5_file_id);

    emit imagefinished();

}
*/

void SegmentListGeostationary::ComposeSegmentImageHDFInThread(QStringList filelist, QVector<QString> spectrumvector, QVector<bool> inversevector )
{

    quint8 valcontrastred = 0, valcontrastgreen = 0, valcontrastblue = 0;
    QRgb *row_col;
    quint16 rc, gc, bc;

    int r,g, b;

    QImage *im;
    QStringList strlistout;
    QString inFileName;
    QString outFileName;

    im = imageptrs->ptrimageGeostationary;


    for(int j = 0; j < filelist.size(); j++)
    {
        QString teststring = filelist.at(j).mid(filelist.at(j).length()-3);
        inFileName = this->getImagePath() + "/" + filelist.at(j);
        outFileName = filelist.at(j);

        if(teststring == ".gz" || teststring == ".GZ") // compressed HDF
        {

            QFile inFile(inFileName);
            inFile.open(QIODevice::ReadOnly);
            QByteArray compressed = inFile.readAll();

            QByteArray decompressed;
            strlistout.append(filelist.at(j).mid(0, filelist.at(j).length()-3));
            QFile outFile(filelist.at(j).mid(0, filelist.at(j).length()-3));

            if(QCompressor::gzipDecompress(compressed, decompressed))
            {
                outFile.open(QIODevice::WriteOnly);
                QDataStream out(&outFile);
                out.writeRawData(decompressed.constData(), decompressed.length());
                qDebug() << "writing decompressed file " << strlistout.at(j);
            }
            else
                qDebug() << "-----> gzipDecompress failed !";
        }
        else  // already decompressed HDF
        {
            strlistout.append(filelist.at(j));

            QFile::copy(inFileName, outFileName);
        }


    }

    QStringList DatasetName;

    if(kindofimage == "VIS_IR")
    {
        imageptrs->ptrRed[0] = new quint16[2288 * 2288];
        memset(imageptrs->ptrRed[0], 0, 2288 * 2288 * sizeof(quint16));
        DatasetName.append("/NOMChannel" + filelist.at(0).mid(40, 3));
    }
    else if(kindofimage == "VIS_IR Color")
    {
        imageptrs->ptrRed[0] = new quint16[2288 * 2288];
        memset(imageptrs->ptrRed[0], 0, 2288 * 2288 * sizeof(quint16));
        DatasetName.append("/NOMChannel" + filelist.at(0).mid(40, 3));
        imageptrs->ptrGreen[0] = new quint16[2288 * 2288];
        memset(imageptrs->ptrGreen[0], 0, 2288 * 2288 * sizeof(quint16));
        DatasetName.append("/NOMChannel" + filelist.at(1).mid(40, 3));
        imageptrs->ptrBlue[0] = new quint16[2288 * 2288];
        memset(imageptrs->ptrBlue[0], 0, 2288 * 2288 * sizeof(quint16));
        DatasetName.append("/NOMChannel" + filelist.at(2).mid(40, 3));
    }
    else if(kindofimage == "HRV")
    {
        imageptrs->ptrHRV[0] = new quint16[9152 * 9152];
        memset(imageptrs->ptrHRV[0], 0, 9152 * 9152 * sizeof(quint16));
        DatasetName.append("/NOMChannelVIS1KM");
    }


    emit this->progressCounter(10);

    hid_t   h5_file_id[3], nomfileinfo_id[3], nomchannel_id[3];
    herr_t  h5_status[3];

    for(int j = 0; j < filelist.size(); j++)
    {

        if( (h5_file_id[j] = H5Fopen(strlistout.at(j).toLatin1(), H5F_ACC_RDONLY, H5P_DEFAULT)) < 0)
            qDebug() << "File " << strlistout.at(j) << " not open !!";


        if( (nomfileinfo_id[j] = H5Dopen2(h5_file_id[j], "/NomFileInfo", H5P_DEFAULT)) < 0)
            qDebug() << "/NomFileInfo does not exist";
        else
            qDebug() << "Dataset '/NomFileInfo' is open";

        if( (nomchannel_id[j] = H5Dopen2(h5_file_id[j], DatasetName.at(j).toLatin1(), H5P_DEFAULT)) < 0)
            qDebug() << DatasetName.at(j) + " does not exist";
        else
            qDebug() << "Dataset '" << DatasetName.at(j) << "' is open";
    }

    if(kindofimage == "VIS_IR")
    {
        if((h5_status[0] = H5Dread (nomchannel_id[0], H5T_NATIVE_INT16_g, H5S_ALL, H5S_ALL,
                                    H5P_DEFAULT, imageptrs->ptrRed[0])) < 0)
            qDebug() << "Unable to read NOMChannel" << filelist.at(0).mid(40, 3) << " dataset";
    }
    else if(kindofimage == "VIS_IR Color")
    {
        if((h5_status[0] = H5Dread (nomchannel_id[0], H5T_NATIVE_INT16_g, H5S_ALL, H5S_ALL,
                                    H5P_DEFAULT, imageptrs->ptrRed[0])) < 0)
            qDebug() << "Unable to read NOMChannel" << filelist.at(0).mid(40, 3) << " dataset";
        if((h5_status[1] = H5Dread (nomchannel_id[1], H5T_NATIVE_INT16_g, H5S_ALL, H5S_ALL,
                                    H5P_DEFAULT, imageptrs->ptrGreen[0])) < 0)
            qDebug() << "Unable to read NOMChannel" << filelist.at(1).mid(40, 3) << " dataset";
        if((h5_status[2] = H5Dread (nomchannel_id[2], H5T_NATIVE_INT16_g, H5S_ALL, H5S_ALL,
                                    H5P_DEFAULT, imageptrs->ptrBlue[0])) < 0)
            qDebug() << "Unable to read NOMChannel" << filelist.at(2).mid(40, 3) << " dataset";
    } else if(kindofimage == "HRV")
    {
        if((h5_status[0] = H5Dread (nomchannel_id[0], H5T_NATIVE_INT16_g, H5S_ALL, H5S_ALL,
                                    H5P_DEFAULT, imageptrs->ptrHRV[0])) < 0)
            qDebug() << "Unable to read NOMChannelVIS1KM dataset";
    }

    emit this->progressCounter(20);

    quint16 stat_min[3];
    quint16 stat_max[3];

    if(kindofimage == "VIS_IR")
    {
        CalculateMinMax(2288, 2288, imageptrs->ptrRed[0], stat_min[0], stat_max[0]);
        qDebug() << QString("0 stat min = %1 stat max = %2").arg(stat_min[0]).arg(stat_max[0]);
    }
    else if(kindofimage == "VIS_IR Color")
    {
        CalculateMinMax(2288, 2288, imageptrs->ptrRed[0], stat_min[0], stat_max[0]);
        CalculateMinMax(2288, 2288, imageptrs->ptrGreen[0], stat_min[1], stat_max[1]);
        CalculateMinMax(2288, 2288, imageptrs->ptrBlue[0], stat_min[2], stat_max[2]);
        qDebug() << QString("0 stat min = %1 stat max = %2").arg(stat_min[0]).arg(stat_max[0]);
        qDebug() << QString("1 stat min = %1 stat max = %2").arg(stat_min[1]).arg(stat_max[1]);
        qDebug() << QString("2 stat min = %1 stat max = %2").arg(stat_min[2]).arg(stat_max[2]);

    } else if(kindofimage == "HRV")
    {
        CalculateMinMax(9152, 9152, imageptrs->ptrHRV[0], stat_min[0], stat_max[0]);
        qDebug() << QString("0 stat min = %1 stat max = %2").arg(stat_min[0]).arg(stat_max[0]);
    }

    int nlin = 0, npix = 0;
    int deltaprogress, deltaprogresscounter = 30;

    if(kindofimage == "VIS_IR" || kindofimage == "VIS_IR Color")
    {
        nlin = 2288;
        npix = 2288;
        deltaprogress = 2281/70;
    } else if(kindofimage == "HRV")
    {
        nlin = 9152;
        npix = 9152;
        deltaprogress = 9152/70;
    }

    emit this->progressCounter(30);

    for(int line = 0; line < nlin; line++)
    {
        if( line % deltaprogress == 0)
        {
            deltaprogresscounter++;
            emit this->progressCounter(deltaprogresscounter);
        }

        row_col = (QRgb*)im->scanLine(line);

        for (int pixelx = 0 ; pixelx < npix; pixelx++)
        {
            if(kindofimage == "VIS_IR Color")
            {
                rc = *(imageptrs->ptrRed[0] + line * npix + pixelx);
                gc = *(imageptrs->ptrGreen[0] + line * npix + pixelx);
                bc = *(imageptrs->ptrBlue[0] + line * npix + pixelx);

                if( rc >= 65528 || rc == 0 )
                    valcontrastred = 0;
                else
                {
                    this->SetupContrastStretch( stat_min[0], 0, stat_max[0], 255);
                    valcontrastred = ContrastStretch(rc);
                }
                if( gc >= 65528 || gc == 0 )
                    valcontrastgreen = 0;
                else
                {
                    this->SetupContrastStretch( stat_min[1], 0, stat_max[1], 255);
                    valcontrastgreen = ContrastStretch(gc);
                }
                if( bc >= 65528 || bc == 0 )
                    valcontrastblue = 0;
                else
                {
                    this->SetupContrastStretch( stat_min[2], 0, stat_max[2], 255);
                    valcontrastblue = ContrastStretch(bc);
                }

            }
            else if(kindofimage == "VIS_IR")
            {
                rc = *(imageptrs->ptrRed[0] + line * npix + pixelx);

                if( rc >= 65528 || rc == 0 )
                    valcontrastred = 0;
                else
                {
                    this->SetupContrastStretch( stat_min[0], 0, stat_max[0], 255);
                    valcontrastred = ContrastStretch(rc);
                }
                *(imageptrs->ptrRed[0] + line * npix + pixelx) = valcontrastred;

            }
            else if(kindofimage == "HRV")
            {
                rc = *(imageptrs->ptrHRV[0] + line * npix + pixelx);

                if( rc >= 65528 || rc == 0 )
                    valcontrastred = 0;
                else
                {
                    this->SetupContrastStretch( stat_min[0], 0, stat_max[0], 255);
                    valcontrastred = ContrastStretch(rc);
                }

            }

            if(kindofimage == "VIS_IR Color")
            {

                if(inversevector[0])
                    valcontrastred = 255 - valcontrastred;
                if(inversevector[1])
                    valcontrastgreen = 255 - valcontrastgreen;
                if(inversevector[2])
                    valcontrastblue = 255 - valcontrastblue;

                r = quint8(valcontrastred);
                g = quint8(valcontrastgreen);
                b = quint8(valcontrastblue);

                row_col[pixelx] = qRgb(r,g,b);

            }
            else if( kindofimage == "VIS_IR" || kindofimage == "HRV")
            {
                if(inversevector[0])
                    valcontrastred = 255 - valcontrastred;

                r = quint8(valcontrastred);
                g = quint8(valcontrastred);
                b = quint8(valcontrastred);
                row_col[pixelx] = qRgb(r,g,b);

            }
        }
    }

    emit this->progressCounter(100);

    for(int j = 0; j < filelist.size(); j++)
    {

        H5Dclose(nomfileinfo_id[j]);
        H5Dclose(nomchannel_id[j]);
        H5Fclose(h5_file_id[j]);
    }

    QApplication::restoreOverrideCursor();
    emit signalcomposefinished(kindofimage, geoindex);

}

void SegmentListGeostationary::ComposeSegmentImagenetCDFInThread() //(QStringList filelist, QVector<QString> spectrumvector, QVector<bool> inversevector , int histogrammethod)
{
    QString ncfile[3];
    QByteArray arrayncfile[3];
    const char* pncfile[3];
    int ncfileid[3];
    int retval;
    int varid;
    QImage *im;
    float max_radiance_value_of_valid_pixels[3];
    float mean_radiance_value_of_valid_pixels[3];
    float min_radiance_value_of_valid_pixels[3];

    emit this->progressCounter(0);

    nc_type rh_type;
    int rh_ndims;
    int  rh_dimids[NC_MAX_VAR_DIMS];
    int rh_natts;
    size_t xdim=0, ydim=0;
    float scale_factor[3];
    float add_offset[3];
    int fillvalue[3];
    float nominal_satellite_subpoint_lon;


    QStringList filelistsorted;

    for(int i = 0; i < this->spectrumvector.count(); i++)
    {
        for(int j = 0; j < this->segmentfilelist.count(); j++)
        {
            if(this->segmentfilelist[j].mid(opts.geosatellites.at(geoindex).indexspectrum, opts.geosatellites.at(geoindex).spectrumlist.at(0).length()) ==
                    this->spectrumvector.at(i))
                filelistsorted.append(this->segmentfilelist[j]);
        }
    }


    for(int j = 0; j < filelistsorted.size(); j++)
    {
        ncfile[j] = this->getImagePath() + "/" + filelistsorted.at(j);
        arrayncfile[j] = ncfile[j].toUtf8();
        pncfile[j] = arrayncfile[j].constData();

        //qDebug() << "Starting netCDF file " + ncfile[j];
        retval = nc_open(pncfile[j], NC_NOWRITE, &ncfileid[j]);
        if(retval != NC_NOERR) qDebug() << "error opening netCDF file " << this->segmentfilelist.at(j);

        retval = nc_inq_varid(ncfileid[j], "max_radiance_value_of_valid_pixels", &varid);
        if (retval != NC_NOERR) qDebug() << "error reading max_radiance_value_of_valid_pixels id";
        retval = nc_get_var_float(ncfileid[j], varid, &max_radiance_value_of_valid_pixels[j]);
        if (retval != NC_NOERR) qDebug() << "error reading max_radiance_value_of_valid_pixels values";

        retval = nc_inq_varid(ncfileid[j], "mean_radiance_value_of_valid_pixels", &varid);
        if (retval != NC_NOERR) qDebug() << "error reading mean_radiance_value_of_valid_pixels id";
        retval = nc_get_var_float(ncfileid[j], varid, &mean_radiance_value_of_valid_pixels[j]);
        if (retval != NC_NOERR) qDebug() << "error reading mean_radiance_value_of_valid_pixels values";

        retval = nc_inq_varid(ncfileid[j], "min_radiance_value_of_valid_pixels", &varid);
        if (retval != NC_NOERR) qDebug() << "error reading min_radiance_value_of_valid_pixels id";
        retval = nc_get_var_float(ncfileid[j], varid, &min_radiance_value_of_valid_pixels[j]);
        if (retval != NC_NOERR) qDebug() << "error reading min_radiance_value_of_valid_pixels values";


        retval = nc_inq_varid(ncfileid[j], "Rad", &varid);
        if (retval != NC_NOERR) qDebug() << "error reading Rad id";
        retval = nc_inq_var (ncfileid[j], varid, 0, &rh_type, &rh_ndims, rh_dimids, &rh_natts);
        if (retval != NC_NOERR) qDebug() << "error reading inq var";
        retval = nc_inq_dimlen(ncfileid[j], rh_dimids[0], &xdim);
        if (retval != NC_NOERR) qDebug() << "error reading xdim";
        retval = nc_inq_dimlen(ncfileid[j], rh_dimids[1], &ydim);
        if (retval != NC_NOERR) qDebug() << "error reading ydim";
        retval = nc_get_att_float(ncfileid[j], varid, "scale_factor", &scale_factor[j]);
        if (retval != NC_NOERR) qDebug() << "error reading scale_factor";
        retval = nc_get_att_float(ncfileid[j], varid, "add_offset", &add_offset[j]);
        if (retval != NC_NOERR) qDebug() << "error reading add_offset";
        retval = nc_get_att_int(ncfileid[j], varid, "_FillValue", &fillvalue[j]);
        if (retval != NC_NOERR) qDebug() << "error reading _FillValue (1324)";


        qDebug() << QString("scale_factor = %1").arg(scale_factor[j]);
        qDebug() << QString("add_offset = %1").arg(add_offset[j]);
        qDebug() << QString("_FillValue = %1").arg(fillvalue[j]);

        this->number_of_columns = xdim;
        this->number_of_lines = ydim;


        if(j==0)
        {
            imageptrs->fillvalue[j] = fillvalue[j];
            imageptrs->ptrRed[0] = new quint16[xdim * ydim];
            memset(imageptrs->ptrRed[0], 0, xdim * ydim * sizeof(quint16));
            retval = nc_get_var_ushort(ncfileid[j], varid, imageptrs->ptrRed[0]);
            if (retval != NC_NOERR)
                qDebug() << "error reading Rad values";
            else
            {
                CalculateMinMax(j, xdim, ydim, imageptrs->ptrRed[0], fillvalue[0]);
                //CalculateLUTGeo(j);
                normalizeMinMax(xdim, ydim, imageptrs->ptrRed[0], stat_min[0], stat_max[0], fillvalue[0], 1023);
                equalizeHistogram(imageptrs->ptrRed[0], xdim, ydim, j, fillvalue[0], 1023);
            }
        } else if(j==1)
        {
            imageptrs->fillvalue[j] = fillvalue[j];
            imageptrs->ptrGreen[0] = new quint16[xdim * ydim];
            memset(imageptrs->ptrGreen[0], 0, xdim * ydim * sizeof(quint16));
            retval = nc_get_var_ushort(ncfileid[j], varid, imageptrs->ptrGreen[0]);
            if (retval != NC_NOERR)
                qDebug() << "error reading Rad values";
            else
            {
                CalculateMinMax(j, xdim, ydim, imageptrs->ptrGreen[0], fillvalue[1]);
                //CalculateLUTGeo(j);
                normalizeMinMax(xdim, ydim, imageptrs->ptrGreen[0], stat_min[1], stat_max[1], fillvalue[1], 1023);
                equalizeHistogram(imageptrs->ptrGreen[0], xdim, ydim, j, fillvalue[1], 1023);
            }
        } else if(j == 2)
        {
            imageptrs->fillvalue[j] = fillvalue[j];
            imageptrs->ptrBlue[0] = new quint16[xdim * ydim];
            memset(imageptrs->ptrBlue[0], 0, xdim * ydim * sizeof(quint16));
            retval = nc_get_var_ushort(ncfileid[j], varid, imageptrs->ptrBlue[0]);
            if (retval != NC_NOERR)
                qDebug() << "error reading Rad values";
            else
            {
                CalculateMinMax(j, xdim, ydim, imageptrs->ptrBlue[0], fillvalue[2]);
                //CalculateLUTGeo(j);
                normalizeMinMax(xdim, ydim, imageptrs->ptrBlue[0], stat_min[2], stat_max[2], fillvalue[2], 1023);
                equalizeHistogram(imageptrs->ptrBlue[0], xdim, ydim, j, fillvalue[2], 1023);
            }
        }

        long cnt_dqf0, cnt_dqf1, cnt_dqf2, cnt_dqf3;
        cnt_dqf0 = 0;
        cnt_dqf1 = 0;
        cnt_dqf2 = 0;
        cnt_dqf3 = 0;


        //        retval = nc_inq_varid(ncfileid[j], "DQF", &varid);
        //        if (retval != NC_NOERR) qDebug() << "error reading DQF id";

        //        imageptrs->ptrDQF[j] = new qint8[xdim * ydim];
        //        memset(imageptrs->ptrDQF[j], 0, xdim * ydim * sizeof(qint8));
        //        retval = nc_get_var(ncfileid[j], varid, imageptrs->ptrDQF[0]);
        //        if (retval != NC_NOERR)
        //            qDebug() << "error reading DQF values";
        //        else
        //        {
        //            qDebug() << "No errors reading DQF values";
        //            for(int i = 0; i < xdim * ydim; i++)
        //            {
        //                if( imageptrs->ptrDQF[j][i] == 0)
        //                    cnt_dqf0++;
        //                else if( imageptrs->ptrDQF[j][i] == 1)
        //                    cnt_dqf1++;
        //                else if( imageptrs->ptrDQF[j][i] == 2)
        //                    cnt_dqf2++;
        //                else if( imageptrs->ptrDQF[j][i] == 3)
        //                    cnt_dqf3++;

        //            }
        //            qDebug() << QString("# DQF 0 = %1").arg(cnt_dqf0);
        //            qDebug() << QString("# DQF 1 = %1").arg(cnt_dqf1);
        //            qDebug() << QString("# DQF 2 = %1").arg(cnt_dqf2);
        //            qDebug() << QString("# DQF 3 = %1").arg(cnt_dqf3);


        //        }



        qDebug() << "type is = " << rh_type;
        qDebug() << "number of dimensions = " << rh_ndims;
        qDebug() << "rh_dimids[0] = " << rh_dimids[0] << " " << rh_dimids[1];
        qDebug() << "rh_natts = " << rh_natts;
        qDebug() << "xdim = " << xdim << " ydim = " << ydim;


        qDebug() << "min_radiance_value_of_valid_pixels = " << min_radiance_value_of_valid_pixels[j];
        qDebug() << "max_radiance_value_of_valid_pixels = " << max_radiance_value_of_valid_pixels[j];
        qDebug() << "mean_radiance_value_of_valid_pixels = " << mean_radiance_value_of_valid_pixels[j];


        qDebug() << "stat_min = " << stat_min[j];
        qDebug() << "stat_max = " << stat_max[j];

        retval = nc_inq_varid(ncfileid[j], "nominal_satellite_subpoint_lon", &varid);
        if (retval != NC_NOERR) qDebug() << "error reading nominal_satellite_subpoint_lon id";
        retval = nc_get_var_float(ncfileid[j], varid, &nominal_satellite_subpoint_lon);
        if (retval != NC_NOERR) qDebug() << "error reading nominal_satellite_subpoint_lon values";

        qDebug() << "nominal_satellite_subpoint_lon = " << nominal_satellite_subpoint_lon;
        //this->geosatlon = nominal_satellite_subpoint_lon;

        float scale_factor_x, add_offset_x;
        float scale_factor_y, add_offset_y;

        retval = nc_inq_varid(ncfileid[j], "x", &varid);
        if (retval != NC_NOERR) qDebug() << "error reading x id";
        retval = nc_get_att_float(ncfileid[j], varid, "scale_factor", &scale_factor_x);
        if (retval != NC_NOERR) qDebug() << "error reading scale_factor x";
        retval = nc_get_att_float(ncfileid[j], varid, "add_offset", &add_offset_x);
        if (retval != NC_NOERR) qDebug() << "error reading add_offset x";

        retval = nc_inq_varid(ncfileid[j], "y", &varid);
        if (retval != NC_NOERR) qDebug() << "error reading y id";
        retval = nc_get_att_float(ncfileid[j], varid, "scale_factor", &scale_factor_y);
        if (retval != NC_NOERR) qDebug() << "error reading scale_factor y";
        retval = nc_get_att_float(ncfileid[j], varid, "add_offset", &add_offset_y);
        if (retval != NC_NOERR) qDebug() << "error reading add_offset y";

        qDebug() << QString("scale_factor_x = %1, add_offset_x = %2").arg(scale_factor_x).arg(add_offset_x);
        qDebug() << QString("scale_factor_y = %1, add_offset_y = %2").arg(scale_factor_y).arg(add_offset_y);


        retval = nc_close(ncfileid[j]);
        if (retval != NC_NOERR) qDebug() << "error closing file1";

    }

    quint16 rc, gc, bc;
    quint16 true_green;
    quint16 indexoutrc = 0, indexoutgc = 0, indexoutbc = 0;
    int r = 0, g = 0, b = 0;
    QRgb *row_col;
    //    qint8 dqfvalue[3];

    imageptrs->InitializeImageGeostationary(xdim, ydim);
    im = imageptrs->ptrimageGeostationary;

    int progcounter = 30;
    emit this->progressCounter(progcounter);


    if(this->pseudocolor) // R -> C02; G -> C03; B -> C01
    {
        for(int line = 0; line < ydim; line++)
        {
            for (int pixelx = 0 ; pixelx < xdim; pixelx++)
            {
                if(kindofimage == "VIS_IR Color")
                {
                    rc = *(imageptrs->ptrRed[0] + line * xdim + pixelx);
                    gc = *(imageptrs->ptrGreen[0] + line * xdim + pixelx);
                    bc = *(imageptrs->ptrBlue[0] + line * xdim + pixelx);

                    if(rc != fillvalue[0] && gc != fillvalue[1] && bc != fillvalue[2] )
                    {
                        true_green = (quint16)qMin(qMax(qRound(0.48358168 * (float)rc + 0.45706946 * (float)bc + 0.06038137 * (float)gc), 0), 1023);
                        *(imageptrs->ptrGreen[0] + line * xdim + pixelx) = true_green;
                    }
                }
            }
        }
    }

    for(int line = 0; line < ydim; line++)
    {
        row_col = (QRgb*)im->scanLine(line);

        for (int pixelx = 0 ; pixelx < xdim; pixelx++)
        {
            if(kindofimage == "VIS_IR Color")
            {

                rc = *(imageptrs->ptrRed[0] + line * xdim + pixelx);
                gc = *(imageptrs->ptrGreen[0] + line * xdim + pixelx);
                bc = *(imageptrs->ptrBlue[0] + line * xdim + pixelx);

                //                dqfvalue[0] = *(imageptrs->ptrDQF[0] + line * xdim + pixelx);
                //                dqfvalue[1] = *(imageptrs->ptrDQF[1] + line * xdim + pixelx);
                //                dqfvalue[2] = *(imageptrs->ptrDQF[2] + line * xdim + pixelx);

                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(rc != fillvalue[0])
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - imageptrs->minRadianceIndex[0] ) / (float)(imageptrs->maxRadianceIndex[0] - imageptrs->minRadianceIndex[0])), 0), 1023);
                    if(gc != fillvalue[1])
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(gc - imageptrs->minRadianceIndex[1] ) / (float)(imageptrs->maxRadianceIndex[1] - imageptrs->minRadianceIndex[1])), 0), 1023);
                    if(bc != fillvalue[2])
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(bc - imageptrs->minRadianceIndex[2] ) / (float)(imageptrs->maxRadianceIndex[2] - imageptrs->minRadianceIndex[2])), 0), 1023);
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(rc != fillvalue[0])
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(gc - this->stat_min[1] ) / (float)(this->stat_max[1] - this->stat_min[1])), 0), 1023);
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(bc - this->stat_min[2] ) / (float)(this->stat_max[2] - this->stat_min[2])), 0), 1023);
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( rc != fillvalue[0])
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(gc - this->stat_min[1] ) / (float)(this->stat_max[1] - this->stat_min[1])), 0), 1023);
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(bc - this->stat_min[2] ) / (float)(this->stat_max[2] - this->stat_min[2])), 0), 1023);

                        indexoutrc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[0][rc]), 0), 1023);
                        indexoutgc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[1][gc]), 0), 1023);
                        indexoutbc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[2][bc]), 0), 1023);
                    }
                }

                //                if( (rc == fillvalue[0] && dqfvalue[0] == -1) || (gc == fillvalue[1] && dqfvalue[1] == -1) || (bc == fillvalue[2] && dqfvalue[2] == -1))
                if( (rc == fillvalue[0]) || (gc == fillvalue[1]) || (bc == fillvalue[2]))
                {
                    r = 0;
                    g = 0;
                    b = 0;
                }
                else
                {
                    r = quint16(this->inversevector[0] ? (1023 - indexoutrc)/4 : indexoutrc/4);
                    g = quint16(this->inversevector[1] ? (1023 - indexoutgc)/4 : indexoutgc/4);
                    b = quint16(this->inversevector[2] ? (1023 - indexoutbc)/4 : indexoutbc/4);
                }

            }
            else if(kindofimage == "VIS_IR")
            {
                rc = *(imageptrs->ptrRed[0] + line * xdim + pixelx);
                //                dqfvalue[0] = *(imageptrs->ptrDQF[0] + line * xdim + pixelx);

                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(rc != fillvalue[0])
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - imageptrs->minRadianceIndex[0] ) / (float)(imageptrs->maxRadianceIndex[0] - imageptrs->minRadianceIndex[0])), 0), 1023);
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(rc != fillvalue[0])
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                }
                else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( rc != fillvalue[0])
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        indexoutrc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[0][indexoutrc]), 0), 1023);
                    }
                }

                if( rc == fillvalue[0] ) //&& dqfvalue[0] == -1)
                {
                    r = 0;
                    g = 0;
                    b = 0;
                }
                else if( rc == fillvalue[0] ) // && dqfvalue[0] == 2 )
                {
                    r = 255;
                    g = 255;
                    b = 255;

                }
                else
                {
                    r = quint16(this->inversevector[0] ? (1023 - indexoutrc)/4 : indexoutrc/4);
                    g = r;
                    b = r;
                }

            }
            row_col[pixelx] = qRgb(r,g,b);

        }
        if(line % 160 == 0)
        {
            progcounter++;
            emit this->progressCounter(progcounter);
        }
    }


    emit this->progressCounter(100);
    emit signalcomposefinished(kindofimage, geoindex);
}

void SegmentListGeostationary::ComposeSegmentImagenetCDFMTGInThreadSerial() // Serial
{

    QString ncfile;
    QByteArray arrayncfile;
    const char* pncfile;
    int ncfileid;
    int grp_data;
    int grp_channel;
    int grp_measured;
    int grp_spectrum;

    int retval;
    int varid;
    QImage *im;
    float max_radiance_value_of_valid_pixels[3];
    float mean_radiance_value_of_valid_pixels[3];
    float min_radiance_value_of_valid_pixels[3];

    emit this->progressCounter(10);

    nc_type rh_type;
    int rh_ndims;
    int  rh_dimids[NC_MAX_VAR_DIMS];
    int rh_natts;
    size_t xdim=0, ydim=0;
    float scale_factor[3];
    float add_offset[3];
    quint16 fillvalue[3];
    float nominal_satellite_subpoint_lon;
    bool trailfilefound = false;

    ushort end_position_row;
    ushort end_position_column;
    ushort start_position_row;
    ushort start_position_column;
    ushort total_number_of_rows;
    ushort total_number_of_columns;

    double gamma = opts.meteosatgamma;
    double gammafactor = 255 / pow(255, gamma);
    quint16 valgamma;
    quint8 valcontrast;


    ushort *effective_radiance_data;
    int geoindex = this->getGeoSatelliteIndex();

    QStringList spectrumlist = opts.geosatellites.at(geoindex).spectrumlist;
    effective_radiance_data = NULL;


    qDebug() << "Start SegmentListGeostationary::ComposeSegmentImagenetCDFMTGInThreadSerial() size = " << this->segmentfilelist.size();
    qDebug() << "Spectrum vector count = " << this->spectrumvector.count() << " kindofimage = " << kindofimage;
    if(this->histogrammethod == CMB_HISTO_NONE_95)
        qDebug() << "histgrammethod = CMB_HISTO_NONE_95";
    else if(this->histogrammethod == CMB_HISTO_NONE_100)
        qDebug() << "histgrammethod = CMB_HISTO_NONE_100";
    else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
        qDebug() << "histgrammethod = CMB_HISTO_EQUALIZE";

    QElapsedTimer timer;
    timer.start();

    // in include file we have the following definition : quint 16 imageptrs->ptrRed[10];
    // ptrBlue and ptrGreen are not used
    for(int j = 0; j < this->segmentfilelist.size(); j++)
    {
        if(this->segmentfilelist.at(j).contains("TRAIL"))
        {
            trailfilefound = true;
            ncfile = this->getImagePath() + "/" + this->segmentfilelist.at(j);
            arrayncfile = ncfile.toUtf8();
            pncfile = arrayncfile.constData();

            //qDebug() << "Starting netCDF file " + ncfile;
            retval = nc_open(pncfile, NC_NOWRITE, &ncfileid);
            if(retval != NC_NOERR) qDebug() << "error opening netCDF file " << this->segmentfilelist.at(j);

            retval = nc_inq_ncid(ncfileid, "data", &grp_data);
            if(retval != NC_NOERR) qDebug() << "error opening data group";

            for(int i = 0; i < (kindofimage == "VIS_IR Color" ? 3 : 1); i++)
            {

                QString strspectrum = "data/" + this->spectrumvector.at(i);
                QByteArray ba = strspectrum.toLocal8Bit();
                const char *c_channel = ba.data();
                retval = nc_inq_grp_full_ncid(ncfileid, c_channel, &grp_spectrum);
                if(retval != NC_NOERR) qDebug() << "error opening " << strspectrum;

                if ((retval = nc_inq_varid(grp_spectrum, "number_of_rows", &varid)))
                    ERR(retval);
                if ((retval = nc_get_var_ushort(grp_spectrum, varid, &total_number_of_rows)))
                    ERR(retval);
                if ((retval = nc_inq_varid(grp_spectrum, "number_of_columns", &varid)))
                    ERR(retval);
                if ((retval = nc_get_var_ushort(grp_spectrum, varid, &total_number_of_columns)))
                    ERR(retval);
                imageptrs->mtg_total_number_of_columns[i] = total_number_of_columns;
                imageptrs->mtg_total_number_of_rows[i] = total_number_of_rows;
                imageptrs->ptrRed[i] = new quint16[total_number_of_columns * total_number_of_rows];

                qDebug() << QString("Total number of rows = %1, columns = %2").arg(total_number_of_rows).arg(total_number_of_columns);
            }
        }
    }

    for(int j = 0; j < this->segmentfilelist.size(); j++)
    {
        if(this->segmentfilelist.at(j).contains("BODY"))
        {
            ncfile = this->getImagePath() + "/" + this->segmentfilelist.at(j);
            arrayncfile = ncfile.toUtf8();
            pncfile = arrayncfile.constData();

            int ind = ncfile.indexOf(".nc");
            QString findex = ncfile.mid(ind - 4, 4);

            qDebug() << "Starting netCDF file : " + findex;
            retval = nc_open(pncfile, NC_NOWRITE, &ncfileid);
            if(retval != NC_NOERR) qDebug() << "error opening netCDF file " << this->segmentfilelist.at(j);

            retval = nc_inq_ncid(ncfileid, "data", &grp_data);
            if(retval != NC_NOERR) qDebug() << "error opening data group";

            for(int i = 0; i < (kindofimage == "VIS_IR Color" ? 3 : 1); i++)
            {
                //qDebug() << "reading radiance from channel " << this->spectrumvector.at(i);

                QString strmeasured = "data/" + this->spectrumvector.at(i) + "/measured";
                QByteArray ba = strmeasured.toLocal8Bit();
                const char *c_channel = ba.data();
                retval = nc_inq_grp_full_ncid(ncfileid, c_channel, &grp_measured);
                if(retval != NC_NOERR) qDebug() << "error opening " << strmeasured;


                if ((retval = nc_inq_varid(grp_measured, "start_position_row", &varid)))
                    ERR(retval);
                if ((retval = nc_get_var_ushort(grp_measured, varid, &start_position_row)))
                    ERR(retval);
                if ((retval = nc_inq_varid(grp_measured, "start_position_column", &varid)))
                    ERR(retval);
                if ((retval = nc_get_var_ushort(grp_measured, varid, &start_position_column)))
                    ERR(retval);
                if ((retval = nc_inq_varid(grp_measured, "end_position_row", &varid)))
                    ERR(retval);
                if ((retval = nc_get_var_ushort(grp_measured, varid, &end_position_row)))
                    ERR(retval);
                if ((retval = nc_inq_varid(grp_measured, "end_position_column", &varid)))
                    ERR(retval);
                if ((retval = nc_get_var_ushort(grp_measured, varid, &end_position_column)))
                    ERR(retval);
                //                if(retval == 0 && i == 0)
                //                {
                //                    qDebug() << QString("start position row = %1 column = %2").arg(start_position_row).arg(start_position_column);
                //                    qDebug() << QString("end position row = %1 column = %2").arg(end_position_row).arg(end_position_column);
                //                    qDebug() << QString("nbr of rows = %1 column = %2").arg(end_position_row - start_position_row + 1).arg(
                //                        end_position_column - start_position_column + 1);
                //                }

                imageptrs->mtg_start_position_row[i][j] = start_position_row;
                imageptrs->mtg_end_position_row[i][j] = end_position_row;

                imageptrs->mtg_start_position_column[i][j] = start_position_column;
                imageptrs->mtg_end_position_column[i][j] = end_position_column;


                int nbr_rows = end_position_row - start_position_row + 1;
                int nbr_col = end_position_column - start_position_column + 1;

                effective_radiance_data = new quint16[nbr_rows * nbr_col];

                retval = nc_inq_varid(grp_measured, "effective_radiance", &varid);

                if(retval != NC_NOERR) qDebug() << "error opening effective radiance from channel " << strmeasured;
                retval = nc_get_att_ushort(grp_measured, varid, "_FillValue", &fillvalue[i]);
                if (retval != NC_NOERR) qDebug() << "error reading _FillValue (1809)";
                imageptrs->fillvalue[i] = fillvalue[i];
                //qDebug() << QString("FillValue for color %1 = %2").arg(i).arg(fillvalue[i]);


                retval = nc_get_var_ushort(grp_measured, varid, effective_radiance_data);
                if(retval != NC_NOERR) qDebug() << "error reading effective radiance from channel " << strmeasured;

                //                if(i == 0)
                //                    qDebug() << "copy to ptrRed start_position = " << (start_position_row - 1) * nbr_col;
                memcpy(imageptrs->ptrRed[i] + nbr_col * (start_position_row - 1), effective_radiance_data, sizeof(quint16)*nbr_rows*nbr_col);

                if(effective_radiance_data != NULL)
                    delete [] effective_radiance_data;

            }
            retval = nc_close(ncfileid);
            if (retval != NC_NOERR) qDebug() << "error closing file " << ncfile;
        }

    }

    //qDebug() << "===> The reading of 41 files took " << timer.restart() << "milliseconds";

    quint16 pix[3];

    //    long count_no_fillvalue[3];

    //    count_no_fillvalue[0]= 0;
    //    count_no_fillvalue[1]= 0;
    //    count_no_fillvalue[2]= 0;

    //    for(int line = 0; line < this->total_number_of_rows[0]; line++)
    //    {
    //        for (int pixelx = 0 ; pixelx < this->total_number_of_columns[0]; pixelx++)
    //        {
    //            for(int k = 0; k < 3; k++)
    //            {
    //                pix[k] = *(imageptrs->ptrRed[k] + line * this->total_number_of_columns[0] + pixelx);
    //                if(pix[k] != imageptrs->fillvalue[k])
    //                    count_no_fillvalue[k]++;
    //            }
    //        }
    //    }

    //    qDebug() << "count_no_fillvalue 0 = " << count_no_fillvalue[0];
    //    qDebug() << "count_no_fillvalue 1 = " << count_no_fillvalue[1];
    //    qDebug() << "count_no_fillvalue 2 = " << count_no_fillvalue[2];

    for(int j = 0; j < (kindofimage == "VIS_IR Color" ? 3 : 1); j++)
    {
        CalculateMinMax(j, imageptrs->mtg_total_number_of_columns[j], imageptrs->mtg_total_number_of_rows[j], imageptrs->ptrRed[j], imageptrs->fillvalue[j]);
        CalculateLUTGeoMTG(j);
    }

    //qDebug() << "===> MinMax + LUT took " << timer.restart() << "milliseconds";

    for(int i = 0; i < 3; i++)
    {
        qDebug() << QString("stat_min[%1] = %2 stat_max[%3] = %4").arg(i).arg(stat_min[i]).arg(i).arg(stat_max[i]);
    }

    for (int j = 0; j < 1024; j=j+20)
    {
        qDebug() << "LUT " << j << " " << imageptrs->lut_ch[0][j];
    }

    qDebug() << QString("minRadianceIndex [%1] = %2 maxRadianceIndex [%3] = %4 active_pixels = %5")
                .arg(0).arg(imageptrs->minRadianceIndex[0]).arg(0).arg(imageptrs->maxRadianceIndex[0])
                .arg(this->active_pixels[0]);


    quint16 rc, gc, bc;
    quint16 true_green;
    quint16 indexoutrc = 0, indexoutgc = 0, indexoutbc = 0;
    int r = 0, g = 0, b = 0;
    QRgb *row_col;

    imageptrs->InitializeImageGeostationary(imageptrs->mtg_total_number_of_columns[0], imageptrs->mtg_total_number_of_rows[0]);
    im = imageptrs->ptrimageGeostationary;

    int progcounter = 30;
    emit this->progressCounter(progcounter);



    for(int line = 0; line < imageptrs->mtg_total_number_of_rows[0]; line++)
    {
        row_col = (QRgb*)im->scanLine(line);

        for (int pixelx = 0; pixelx < imageptrs->mtg_total_number_of_columns[0]; pixelx++)
        {
            if(kindofimage == "VIS_IR Color")
            {
                rc = *(imageptrs->ptrRed[0] + (imageptrs->mtg_total_number_of_rows[0] - 1 - line) * imageptrs->mtg_total_number_of_columns[0] + pixelx);
                gc = *(imageptrs->ptrRed[1] + (imageptrs->mtg_total_number_of_rows[0] - 1 - line) * imageptrs->mtg_total_number_of_columns[0] + pixelx);
                bc = *(imageptrs->ptrRed[2] + (imageptrs->mtg_total_number_of_rows[0] - 1 - line) * imageptrs->mtg_total_number_of_columns[0] + pixelx);

                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(rc != imageptrs->fillvalue[0])
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - imageptrs->minRadianceIndex[0] ) / (float)(imageptrs->maxRadianceIndex[0] - imageptrs->minRadianceIndex[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    if(gc != imageptrs->fillvalue[1])
                    {
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(gc - imageptrs->minRadianceIndex[1] ) / (float)(imageptrs->maxRadianceIndex[1] - imageptrs->minRadianceIndex[1])), 0), 1023);
                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    if(bc != imageptrs->fillvalue[2])
                    {
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(bc - imageptrs->minRadianceIndex[2] ) / (float)(imageptrs->maxRadianceIndex[2] - imageptrs->minRadianceIndex[2])), 0), 1023);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(rc != imageptrs->fillvalue[0])
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    if(gc != imageptrs->fillvalue[1])
                    {
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(gc - this->stat_min[1] ) / (float)(this->stat_max[1] - this->stat_min[1])), 0), 1023);
                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    if(bc != imageptrs->fillvalue[2])
                    {
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(bc - this->stat_min[2] ) / (float)(this->stat_max[2] - this->stat_min[2])), 0), 1023);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( rc != imageptrs->fillvalue[0])
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        indexoutrc = (quint16)(qMin(qMax(qRound((float)imageptrs->lut_ch[0][indexoutrc]), 0), 1023));
                        Q_ASSERT(indexoutrc < 1024);

                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    if( gc != imageptrs->fillvalue[1])
                    {
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(gc - this->stat_min[1] ) / (float)(this->stat_max[1] - this->stat_min[1])), 0), 1023);
                        indexoutgc = (quint16)(qMin(qMax(qRound((float)imageptrs->lut_ch[1][indexoutgc]), 0), 1023));
                        Q_ASSERT(indexoutgc < 1024);

                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    if( bc != imageptrs->fillvalue[2])
                    {
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(bc - this->stat_min[2] ) / (float)(this->stat_max[2] - this->stat_min[2])), 0), 1023);
                        indexoutbc = (quint16)(qMin(qMax(qRound((float)imageptrs->lut_ch[2][indexoutbc]), 0), 1023));
                        Q_ASSERT(indexoutbc < 1024);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                }

                if(rc == imageptrs->fillvalue[0]) r = 0;
                if(gc == imageptrs->fillvalue[1]) g = 0;
                if(bc == imageptrs->fillvalue[2]) b = 0;

                r = quint16(this->inversevector[0] ? (255 - r) : r);
                g = quint16(this->inversevector[1] ? (255 - g) : g);
                b = quint16(this->inversevector[2] ? (255 - b) : b);

                row_col[pixelx] = qRgb(r,g,b);

            }
            else if(kindofimage == "VIS_IR")
            {
                rc = *(imageptrs->ptrRed[0] + (imageptrs->mtg_total_number_of_rows[0] - 1 - line) * imageptrs->mtg_total_number_of_columns[0] + pixelx);

                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(rc != imageptrs->fillvalue[0])
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - imageptrs->minRadianceIndex[0] ) / (float)(imageptrs->maxRadianceIndex[0] - imageptrs->minRadianceIndex[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(rc != imageptrs->fillvalue[0])
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);

                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( rc != imageptrs->fillvalue[0])
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(rc - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        indexoutrc = (quint16)(qMin(qMax(qRound((float)imageptrs->lut_ch[0][indexoutrc]), 0), 1023));
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }

                //                if(rc == imageptrs->fillvalue[0])
                //                    r = 0;
                //                else
                //                    r = quint16(this->inversevector[0] ? (255 - r) : r);
                //                g = r;
                //                b = r;
                //                row_col[pixelx] = qRgb(r,g,b);

                if(rc != imageptrs->fillvalue[0])
                {
                    r = quint16(this->inversevector[0] ? (255 - r) : r);
                    g = r;
                    b = r;
                    row_col[pixelx] = qRgb(r,g,b);
                }


            }
        }
        if(line % 280 == 0)
        {
            progcounter++;
            emit this->progressCounter(progcounter);
        }
    }



    delete [] imageptrs->ptrRed[0];

    if(kindofimage == "VIS_IR Color")
    {
        delete [] imageptrs->ptrRed[1];
        delete [] imageptrs->ptrRed[2];
    }
    imageptrs->ptrRed[0] = NULL;
    imageptrs->ptrRed[1] = NULL;
    imageptrs->ptrRed[2] = NULL;


    qDebug() << "===> The image process for NO concurrent took " << timer.elapsed() << "milliseconds";

    emit signalcomposefinished(kindofimage, geoindex);
    emit this->progressCounter(100);

    qDebug() << "****************************************";

}

void SegmentListGeostationary::ComposeSegmentImageXRITMSGInThreadConcurrent()
{
    qDebug() << "start ComposeSegmentImageXRITMSGInThreadConcurrent()";

    emit this->progressCounter(20);

    if(m_GeoSatellite == eGeoSatellite::H9)
    {
        if(kindofimage == "VIS_IR" || kindofimage == "VIS_IR Color")
        {
            for(int i = 0; i < this->segmentfilelist.size(); i++)
            {
                this->concurrentReadFilelistHimawari(this, this->segmentfilelist.at(i));
            }

            //            auto callbackMethod = std::bind(this->concurrentReadFilelistHimawari, this, std::placeholders::_1);
            //            QtConcurrent::blockingMap(this->segmentfilelist, callbackMethod);

            emit this->progressCounter(50);

            //            for (int i = 0; i < this->segmentfilelist.size(); ++i)
            //                this->concurrentReadFilelistHimawari(this, this->segmentfilelist.at(i));

            this->ComposeVISIRHimawari();
            emit this->progressCounter(100);

            emit signalcomposefinished(kindofimage, geoindex);


        }
    }
    else
    {
        if(kindofimage == "VIS_IR" || kindofimage == "VIS_IR Color" || kindofimage == "HRV Color")
        {
            for(int i = 0; i < this->segmentfilelist.size(); i++)
            {
                this->concurrentReadFilelist(this, this->segmentfilelist.at(i));
            }
        }
        if(kindofimage == "HRV" || kindofimage == "HRV Color")
        {
            for(int i = 0; i < this->segmentfilelisthrv.size(); i++)
            {
                this->concurrentReadFilelist(this, this->segmentfilelisthrv.at(i));
            }
        }

        //        auto callbackMethod = std::bind(this->concurrentReadFilelist, this, std::placeholders::_1);

        //        if(kindofimage == "VIS_IR" || kindofimage == "VIS_IR Color" || kindofimage == "HRV Color")
        //        {
        //            QtConcurrent::blockingMap(this->segmentfilelist, callbackMethod);
        //        }

        //        if(kindofimage == "HRV" || kindofimage == "HRV Color")
        //        {
        //            QtConcurrent::blockingMap(this->segmentfilelisthrv, callbackMethod);
        //        }

        emit this->progressCounter(50);

        if(kindofimage == "HRV" || kindofimage == "HRV Color")
        {
            this->ComposeHRV();
            emit this->progressCounter(100);

            emit signalcomposefinished(kindofimage, geoindex);
        }
        else if(kindofimage == "VIS_IR" || kindofimage == "VIS_IR Color")
        {
            this->ComposeVISIR();
            emit this->progressCounter(100);

            emit signalcomposefinished(kindofimage, geoindex);
        }
    }
    qDebug() << "einde ComposeSegmentImageXRITMSGInThreadConcurrent()";
}

void SegmentListGeostationary::concurrentReadFilelist(SegmentListGeostationary *sm, QString llFile)
{

    MSG_header *header;
    MSG_data *msgdat;

    header = new MSG_header();
    msgdat = new MSG_data();

    QString filepath = QString("%1/%2").arg(sm->getImagePath(), llFile);

    int filesequence;
    QString filespectrum;
    QString filedate;
    int channelindex;

    sm->getFilenameParameters(llFile, &filespectrum, &filedate, &filesequence, &channelindex);

    std::ifstream hrit(filepath.toStdString(), (std::ios::binary | std::ios::in) );
    if (hrit.fail())
    {
        std::cerr << "Cannot open input hrit file " << filepath.toStdString() << std::endl;
        delete header;
        delete msgdat;

        return;
    }

    header->read_from(hrit);
    msgdat->read_from(hrit, *header);
    hrit.close();

    //std::cout << *header;

    if (header->segment_id->data_field_format == MSG_NO_FORMAT)
    {
        qDebug() << "Product dumped in binary format. " << (int)header->segment_id->data_field_format;
        delete header;
        delete msgdat;

        return;
    }

    int planned_end_segment = header->segment_id->planned_end_segment_sequence_number;

    int npix = sm->number_of_columns = header->image_structure->number_of_columns;
    int nlin = sm->number_of_lines = header->image_structure->number_of_lines;

    size_t npixperseg = npix*nlin;

    qDebug() << QString("concurrentReadFilelist() %1 channelindex = %2 filesequence = %3")
                .arg(llFile).arg(channelindex).arg(filesequence);

    MSG_SAMPLE *pixels = new MSG_SAMPLE[npixperseg];
    memset(pixels, 0, npixperseg*sizeof(MSG_SAMPLE));
    memcpy(pixels, msgdat->image->data, npixperseg*sizeof(MSG_SAMPLE));

    quint16 c;

    if (filespectrum == "HRV")
    {
        imageptrs->ptrHRV[filesequence] = new quint16[nlin * npix];
        memset(imageptrs->ptrHRV[filesequence], 0, nlin * npix * sizeof(quint16));
    }
    else
    {
        if(channelindex == 0)
        {
            imageptrs->ptrRed[filesequence] = new quint16[nlin * npix];
            memset(imageptrs->ptrRed[filesequence], 0, nlin * npix * sizeof(quint16));
        }
        else if(channelindex == 1)
        {
            imageptrs->ptrGreen[filesequence] = new quint16[nlin * npix];
            memset(imageptrs->ptrGreen[filesequence], 0, nlin * npix * sizeof(quint16));
        }
        else if(channelindex == 2)
        {
            imageptrs->ptrBlue[filesequence] = new quint16[nlin * npix];
            memset(imageptrs->ptrBlue[filesequence], 0, nlin * npix * sizeof(quint16));
        }
        else if(channelindex == 3)
        {
            imageptrs->ptrNight[filesequence] = new quint16[nlin * npix];
            memset(imageptrs->ptrNight[filesequence], 0, nlin * npix * sizeof(quint16));
        }

    }

    for(int line = 0; line < nlin; line++)
    {
        //qDebug() << QString("filesequence = %1 ; nlin * totalsegs - 1 - startLine[filesequence] - line = %2").arg(filesequence).arg(nlin * totalsegs - 1 - startLine[filesequence] - line);

        for (int pixelx = 0 ; pixelx < npix; pixelx++)
        {
            c = *(pixels + line * npix + pixelx);
            if (filespectrum == "HRV")
            {
                *(imageptrs->ptrHRV[filesequence] + line * npix + pixelx) = c;
            }
            else
            {
                if(channelindex == 0)
                    *(imageptrs->ptrRed[filesequence] + line * npix + pixelx) = c;
                else if(channelindex == 1)
                    *(imageptrs->ptrGreen[filesequence] + line * npix + pixelx) = c;
                else if(channelindex == 2)
                    *(imageptrs->ptrBlue[filesequence] + line * npix + pixelx) = c;
                else if(channelindex == 3)
                    *(imageptrs->ptrNight[filesequence] + line * npix + pixelx) = c;
            }
        }
    }

    delete header;
    delete msgdat;
    delete [ ] pixels;

}

void SegmentListGeostationary::concurrentReadFilelistHimawari(SegmentListGeostationary *sm, QString llFile)
{
    MSG_header *header;
    MSG_data *msgdat;
    int     nBuf;
    char    buf[ 32768 ];
    BZFILE* bzfile;
    int     bzerror;


    header = new MSG_header();
    msgdat = new MSG_data();

    QString filepath = QString("%1/%2").arg(sm->getImagePath(), llFile);

    QFile filein(filepath);
    QFileInfo fileinfo(filein);
    QString basename = fileinfo.baseName();


    int filesequence;
    QString filespectrum;
    QString filedate;
    int channelindex;

    sm->getFilenameParameters(llFile, &filespectrum, &filedate, &filesequence, &channelindex);

    QFile fileout(basename);
    fileout.open(QIODevice::WriteOnly);
    QDataStream streamout(&fileout);


    if((bzfile = BZ2_bzopen(fileinfo.absoluteFilePath().toLatin1(),"rb"))==NULL)
    {
        qDebug() << "error in BZ2_bzopen";
    }

    bzerror = BZ_OK;
    while ( bzerror == BZ_OK )
    {
        nBuf = BZ2_bzRead ( &bzerror, bzfile, buf, 32768 );
        if ( bzerror == BZ_OK || bzerror == BZ_STREAM_END)
        {
            streamout.writeRawData(buf, nBuf);
        }
    }

    BZ2_bzclose ( bzfile );

    fileout.close();

    //QByteArray ba = basename.toLatin1();
    //const char *c_segname = ba.data();

    std::ifstream hrit(basename.toStdString(), (std::ios::binary | std::ios::in) );
    if (hrit.fail())
    {
        std::cerr << "Cannot open input Himawari file "
                  << filepath.toStdString() << std::endl;
        return;
    }

    header->read_from(hrit);
    msgdat->read_from_himawari(hrit, *header);
    hrit.close();

    if (header->segment_id->data_field_format == MSG_NO_FORMAT)
    {
        qDebug() << "Product dumped in binary format.";
        delete header;
        delete msgdat;

        return;
    }

    int planned_end_segment = header->segment_id->planned_end_segment_sequence_number;

    int npix = sm->number_of_columns = header->image_structure->number_of_columns;
    int nlin = sm->number_of_lines = header->image_structure->number_of_lines;

    size_t npixperseg = sm->number_of_columns*sm->number_of_lines;

    qDebug() << QString("---->[%1] SegmentListGeostationary::concurrentReadFilelistHimawari() planned end = %2 npix = %3 nlin = %4 filesequence = %5 channelindex = %6").arg(sm->kindofimage).arg(planned_end_segment).arg(sm->number_of_columns).arg(sm->number_of_lines).arg(filesequence).arg(channelindex);

    MSG_SAMPLE *pixels = new MSG_SAMPLE[npixperseg];
    memset(pixels, 0, npixperseg*sizeof(MSG_SAMPLE));
    memcpy(pixels, msgdat->image->data, npixperseg*sizeof(MSG_SAMPLE));

    //    for(int i = 0; i < npixperseg; i++)
    //        pixels[i] = BYTE_SWAP2(pixels[i]);

    //    for (int i = 0; i < 10; ++i)
    //        std::cout << std::hex << std::setfill('0') << std::setw(2) << pixels[i] << " ";
    //    std::cout << std::endl;

    quint16 c;

    if(channelindex == 0)
    {
        imageptrs->ptrRed[filesequence] = new quint16[nlin*npix];
        memset(imageptrs->ptrRed[filesequence], 0, nlin*npix*sizeof(quint16));
    }
    else if(channelindex == 1)
    {
        imageptrs->ptrGreen[filesequence] = new quint16[nlin*npix];
        memset(imageptrs->ptrGreen[filesequence], 0, nlin*npix*sizeof(quint16));
    }
    else if(channelindex == 2)
    {
        imageptrs->ptrBlue[filesequence] = new quint16[nlin*npix];
        memset(imageptrs->ptrBlue[filesequence], 0, nlin*npix*sizeof(quint16));
    }

    for(int line = 0; line < nlin; line++)
    {
        for (int pixelx = 0 ; pixelx < npix; pixelx++)
        {
            c = *(pixels + line * npix + pixelx);
            if(channelindex == 0)
                *(imageptrs->ptrRed[filesequence] + line * npix + pixelx) = BYTE_SWAP2(c);
            else if(channelindex == 1)
                *(imageptrs->ptrGreen[filesequence] + line * npix + pixelx) = BYTE_SWAP2(c);
            else if(channelindex == 2)
                *(imageptrs->ptrBlue[filesequence] + line * npix + pixelx) = BYTE_SWAP2(c);

        }
    }

    delete header;
    delete msgdat;
    delete [] pixels;
}


//Use of QtConcurrent
void SegmentListGeostationary::ComposeSegmentImagenetCDFMTGInThread1()
{
    int ncfileid;
    int grp_data;
    int grp_channel;
    int grp_measured;
    int grp_spectrum;

    int retval;
    int varid;

    float max_radiance_value_of_valid_pixels[4];
    float mean_radiance_value_of_valid_pixels[4];
    float min_radiance_value_of_valid_pixels[4];

    int ndimsp, nvarsp, ngattsp, unlimdimidp;
    //ndimsp	Pointer to location for returned number of dimensions defined for this netCDF dataset. Ignored if NULL.
    //nvarsp	Pointer to location for returned number of variables defined for this netCDF dataset. Ignored if NULL.
    //nattsp	Pointer to location for returned number of global attributes defined for this netCDF dataset. Ignored if NULL.
    //unlimdimidp	Pointer to location for returned ID of the unlimited dimension, if there is one for this netCDF dataset.
    //              If no unlimited length dimension has been defined, -1 is returned. Ignored if NULL.
    //              If there are multiple unlimited dimensions (possible only for netCDF-4 files), only a pointer to the first is returned,
    //              for backward compatibility. If you want them all, use nc_inq_unlimids().

    double geospatial_lat_min, geospatial_lat_max;

    emit this->progressCounter(10);

    nc_type rh_type;
    int rh_ndims;
    int  rh_dimids[NC_MAX_VAR_DIMS];
    int rh_natts;
    size_t xdim=0, ydim=0;
    float scale_factor[4];
    float add_offset[4];
    quint16 fillvalue[4];
    float nominal_satellite_subpoint_lon;
    bool trailfilefound = false;

    ushort end_position_row;
    ushort end_position_column;
    ushort start_position_row;
    ushort start_position_column;
    ushort total_number_of_rows;
    ushort total_number_of_columns;

    ushort index_offset;
    double gamma = opts.meteosatgamma;
    double gammafactor = 255 / pow(255, gamma);
    quint16 valgamma;
    quint16 valcontrast;
    int progcounter = 0;

    QVector<int> vec;

    int geoindex = this->getGeoSatelliteIndex();

    QStringList spectrumlist = opts.geosatellites.at(geoindex).spectrumlist;

    emit this->progressCounter(progcounter);

    qDebug() << "Start SegmentListGeostationary::ComposeSegmentImagenetCDFMTGInThread1() size = " << this->segmentfilelist.size();
    qDebug() << "Spectrum vector count = " << this->spectrumvector.count() << " kindofimage = " << kindofimage;
    if(this->histogrammethod == CMB_HISTO_NONE_95)
        qDebug() << "histgrammethod = CMB_HISTO_NONE_95";
    else if(this->histogrammethod == CMB_HISTO_NONE_100)
        qDebug() << "histgrammethod = CMB_HISTO_NONE_100";
    else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
        qDebug() << "histgrammethod = CMB_HISTO_EQUALIZE";

    QElapsedTimer timer;
    timer.start();
    elapsed_charls = 0;
    timer_charls.start();


    qDebug() << "Nbr of MTG files = " << this->segmentfilelist.size();


    for(int i = 0; i < 4; i++)
    {
        imageptrs->mtg_total_number_of_columns[i] = 0;
        imageptrs->mtg_total_number_of_rows[i] = 0;
    }


    // in include file we have the following definition : quint 16 imageptrs->ptrRed[10];
    // ptrBlue and ptrGreen are not used
    //**********************************************
    // the reading of the netcdf files is sequential
    //**********************************************


    // reading of the TRAIL file
    // for(int j = 0; j < this->segmentfilelist.size(); j++)
    // {
    //     if(this->segmentfilelist.at(j).contains("TRAIL"))
    //     {
    //         trailfilefound = true;
    //         ncfile = this->getImagePath() + "/" + this->segmentfilelist.at(j);
    //         arrayncfile = ncfile.toUtf8();
    //         pncfile = arrayncfile.constData();

    //         qDebug() << "Starting netCDF file " + ncfile;

    //         retval = nc_open(pncfile, NC_NOWRITE, &ncfileid);
    //         if(retval != NC_NOERR) qDebug() << "error opening netCDF file " << this->segmentfilelist.at(j);


    //         retval = nc_inq_ncid(ncfileid, "data", &grp_data);
    //         if(retval != NC_NOERR) qDebug() << "error opening data group";

    //         int numgrps;
    //         int ncids[100];
    //         char grpname[100];

    //         retval = nc_inq_grps(grp_data, &numgrps, ncids);
    //         if(retval != NC_NOERR) qDebug() << "error opening nc_inq_grps";
    //         qDebug() << "Number of groups in data = " << numgrps;
    //         for(int i = 0; i < numgrps; i++)
    //         {
    //             retval = nc_inq_grpname(ncids[i], grpname);
    //             if(retval != NC_NOERR) qDebug() << "error nc_inq_grpname";
    //             qDebug() << "grpname = " << QString::fromLocal8Bit(grpname);

    //         }

    //         for(int i = 0; i < (kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); i++)
    //         {

    //             QString strspectrum = "data/" + this->spectrumvector.at(i);
    //             qDebug() << "strspectrum = " << strspectrum;

    //             QByteArray ba = strspectrum.toLocal8Bit();
    //             const char *c_channel = ba.data();
    //             retval = nc_inq_grp_full_ncid(ncfileid, c_channel, &grp_spectrum);
    //             if(retval != NC_NOERR) qDebug() << "error opening " << strspectrum << " retval = " << retval;

    //             if ((retval = nc_inq_varid(grp_spectrum, "number_of_rows", &varid)))
    //                 ERR(retval);
    //             if ((retval = nc_get_var_ushort(grp_spectrum, varid, &total_number_of_rows)))
    //                 ERR(retval);
    //             if ((retval = nc_inq_varid(grp_spectrum, "number_of_columns", &varid)))
    //                 ERR(retval);
    //             if ((retval = nc_get_var_ushort(grp_spectrum, varid, &total_number_of_columns)))
    //                 ERR(retval);
    //             imageptrs->mtg_total_number_of_columns[i] = total_number_of_columns;
    //             imageptrs->mtg_total_number_of_rows[i] = total_number_of_rows;

    //             qDebug() << QString("===> in TRAIL file ==> mtg_total_number_of_columns[%1] = %2 mtg_total_number_of_rows[%3] = %4")
    //                         .arg(i).arg(imageptrs->mtg_total_number_of_columns[i]).arg(i).arg(imageptrs->mtg_total_number_of_rows[i]);
    //         }
    //         retval = nc_close(ncfileid);
    //         if (retval != NC_NOERR) qDebug() << "error closing file " << ncfile;

    //     }
    // }


    trailfilefound = false;
    if(trailfilefound == false)
    {
        for(int i = 0; i < (kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); i++)
        {
            int grid = fciGridSize(this->spectrumvector.at(i));
            imageptrs->mtg_total_number_of_columns[i] = grid;
            imageptrs->mtg_total_number_of_rows[i] = grid;
        }
    }


    progcounter += 10;
    emit this->progressCounter(10);

    QByteArray ba;

    struct latminmax {
        qreal max;
        qreal min;
    };

    QList<latminmax> veclatminmax;



    for(int j = 0; j < this->segmentfilelist.size(); j++)
    {
        if(this->segmentfilelist.at(j).contains("BODY"))
        {
            QString network_filename = this->getImagePath() + "/" + this->segmentfilelist.at(j);
            QFileInfo networkFile(network_filename);
            QString tempDir = QDir::tempPath(); // Cross-platform temp directory
            QString localPath = tempDir + "/" + networkFile.fileName();
            QString filePath;

            if(opts.copyMTGfiles)
            {
                filePath = localPath;
                // Fast copy with Qt
                QFile::remove(filePath); // Remove if exists
                if (!QFile::copy(network_filename, localPath)) {
                    // Handle error
                    qWarning() << "Failed to copy file to temp ; network_filename = " << network_filename;
                    return;
                }
            }
            else
                filePath = network_filename;

            QByteArray arrayncfile;
            const char* pncfile;


            arrayncfile = filePath.toUtf8();
            pncfile = arrayncfile.constData();

            qDebug() << "Starting netCDF file " + filePath;
            int ind = filePath.indexOf(".nc");
            int findex = filePath.mid(ind - 4, 4).toInt();

            vec.append(findex);

            retval = nc_open(pncfile, NC_NOWRITE, &ncfileid);
            if(retval != NC_NOERR) qDebug() << "error opening netCDF file " << filePath;

            //retval = nc_inq(ncfileid, &ndimsp, &nvarsp, &ngattsp, &unlimdimidp);
            //if(retval != NC_NOERR) qDebug() << "error nc_inq " << this->segmentfilelist.at(j);

            // if ((retval = nc_inq_varid(ncfileid, "index_offset", &varid)))
            //     ERR(retval);
            // if ((retval = nc_get_var_ushort(ncfileid, varid, &index_offset)))
            //     ERR(retval);


            retval = nc_get_att_double(ncfileid, NC_GLOBAL, "geospatial_lat_min", &geospatial_lat_min);
            if(retval != NC_NOERR) qDebug() << "error nc_get_att_double for geospatial_lat_min";

            retval = nc_get_att_double(ncfileid, NC_GLOBAL, "geospatial_lat_max", &geospatial_lat_max);
            if(retval != NC_NOERR) qDebug() << "error nc_get_att_double for geospatial_lat_max";

            qDebug() << QString("index = %1 geospatial lat min = %2 lat max = %3 nbr of global att = %4").arg(j).arg(geospatial_lat_min)
                        .arg(geospatial_lat_max).arg(ngattsp);

            latminmax lmm;
            lmm.max = geospatial_lat_max;
            lmm.min = geospatial_lat_min;
            veclatminmax.append(lmm);

            retval = nc_inq_ncid(ncfileid, "data", &grp_data);
            if(retval != NC_NOERR) qDebug() << "error opening data group";

            for(int i = 0; i < (kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); i++)
            {
                qDebug() << "reading radiance from channel i = " << i << " spectrum = " << this->spectrumvector.at(i);

                // QString strspectrum = this->spectrumvector.at(i);
                // ba = strspectrum.toLocal8Bit();
                // const char *c_channel = ba.data();
                // retval = nc_inq_ncid(grp_data, c_channel, &grp_spectrum);
                // if(retval != NC_NOERR) qDebug() << "error opening " << strspectrum;

                // retval = nc_inq_ncid(grp_spectrum, "measured", &grp_measured);
                // if(retval != NC_NOERR) qDebug() << "error opening " << strspectrum << "/measured";

                QString strmeasured = "/data/" + this->spectrumvector.at(i) + "/measured";
                ba = strmeasured.toLocal8Bit();
                const char *c_measured = ba.data();

                retval = nc_inq_grp_full_ncid(ncfileid, c_measured, &grp_measured);
                if (retval != NC_NOERR) {
                    qDebug() << "group '" << strmeasured << "' not found";
                    nc_close(ncfileid);
                    return;
                }

                // // Get variable id by name
                // retval = nc_inq_varid(grp_measured, "effective_radiance", &varid);
                // if (retval != NC_NOERR) {
                //     qDebug() << "Variable 'effective_radiance' not found";
                //     nc_close(ncfileid);
                //     return;
                // }


                // QString strspectrum = this->spectrumvector.at(i);
                // ba = strspectrum.toLocal8Bit();
                // const char *c_channel = ba.data();
                // retval = nc_inq_ncid(grp_data, c_channel, &grp_spectrum);
                // if(retval != NC_NOERR) qDebug() << "error opening " << strspectrum;

                // retval = nc_inq_ncid(grp_spectrum, "measured", &grp_measured);
                // if(retval != NC_NOERR) qDebug() << "error opening " << strspectrum << "/measured";


                if ((retval = nc_inq_varid(grp_measured, "start_position_row", &varid)))
                    ERR(retval);
                if ((retval = nc_get_var_ushort(grp_measured, varid, &start_position_row)))
                    ERR(retval);

                if ((retval = nc_inq_varid(grp_measured, "start_position_column", &varid)))
                    ERR(retval);
                if ((retval = nc_get_var_ushort(grp_measured, varid, &start_position_column)))
                    ERR(retval);

                if ((retval = nc_inq_varid(grp_measured, "end_position_row", &varid)))
                    ERR(retval);
                if ((retval = nc_get_var_ushort(grp_measured, varid, &end_position_row)))
                    ERR(retval);

                if ((retval = nc_inq_varid(grp_measured, "end_position_column", &varid)))
                    ERR(retval);
                if ((retval = nc_get_var_ushort(grp_measured, varid, &end_position_column)))
                    ERR(retval);


                if ((retval = nc_get_att_ushort(grp_measured, varid, "_FillValue", &fillvalue[i])))
                    ERR(retval);
                if (retval != NC_NOERR) qDebug() << "error reading _FillValue (2605)";
                imageptrs->fillvalue[i] = fillvalue[i];
                qDebug() << QString("FillValue for color %1 = %2").arg(i).arg(fillvalue[i]);


                //                if(retval == 0 && i == 0)
                //                {
                //                    qDebug() << QString("start position row = %1 column = %2").arg(start_position_row).arg(start_position_column);
                //                    qDebug() << QString("end position row = %1 column = %2").arg(end_position_row).arg(end_position_column);
                //                    //qDebug() << QString("j = %1 findex = %2 nbr of rows = %3 column = %4").arg(j).arg(findex).arg(end_position_row - start_position_row + 1).arg(
                //                    //                end_position_column - start_position_column + 1);
                //                }

                imageptrs->mtg_start_position_row[i][findex - 1] = start_position_row;
                imageptrs->mtg_end_position_row[i][findex - 1] = end_position_row;

                imageptrs->mtg_start_position_column[i][findex -1] = start_position_column;
                imageptrs->mtg_end_position_column[i][findex - 1] = end_position_column;

                imageptrs->mtg_nbr_of_rows[i][findex - 1] = end_position_row - start_position_row + 1;
                imageptrs->mtg_nbr_of_columns[i][findex - 1] = end_position_column - start_position_column + 1;

                qDebug() << "reading effective_radiance id ";
                retval = nc_inq_varid(grp_measured, "effective_radiance", &varid);
                if(retval != NC_NOERR) qDebug() << "error opening effective radiance from channel " << strmeasured;
                qDebug() << "effective_radiance id = " << varid;

                // Get variable information
                char var_name[NC_MAX_NAME + 1];
                nc_type var_type;
                int var_ndims, var_dimids[NC_MAX_VAR_DIMS], var_natts;
                size_t dims[NC_MAX_VAR_DIMS];
                size_t total_size = 1;


                retval = nc_inq_var(grp_measured, varid, var_name, &var_type, &var_ndims, var_dimids, &var_natts);
                if(retval != NC_NOERR) qDebug() << "error nc_inq_var id = " << varid;

                for (int i = 0; i < var_ndims; i++) {
                    nc_inq_dimlen(grp_measured, var_dimids[i], &dims[i]);
                    total_size *= dims[i];
                    qDebug() << "Dimension " << i << ": " << dims[i];
                }

                imageptrs->ptrMTG[i][findex - 1] = new quint16[total_size];
                imageptrs->ptrIndex[i][findex - 1] = new quint16[total_size];

                QString strradiance = "/data/" + this->spectrumvector.at(i) + "/measured/effective_radiance";
                ba = strradiance.toLocal8Bit();
                const char *c_radiance = ba.data();

                if(opts.bFciDecomp)
                    retval = nc_get_var_ushort(grp_measured, varid, imageptrs->ptrMTG[i][findex - 1]);
                else
                    retval = read_charls_compressed_ushort(pncfile, c_radiance, grp_measured,  varid, imageptrs->ptrMTG[i][findex - 1]);

                if(retval != NC_NOERR) qDebug() << "error reading effective radiance from channel " << strmeasured << " findex = " << findex << " error = " << retval;

                retval = nc_inq_varid(grp_measured, "index_map", &varid);
                if(retval != NC_NOERR) qDebug() << "error opening index_map from channel " << strmeasured;

                QString strindex_map = "/data/" + this->spectrumvector.at(i) + "/measured/index_map";
                ba = strradiance.toLocal8Bit();
                const char *c_index_map = ba.data();

                if(opts.bFciDecomp)
                    retval = nc_get_var_ushort(grp_measured, varid, imageptrs->ptrIndex[i][findex - 1]);
                else
                    retval = read_charls_compressed_ushort(pncfile, c_index_map, grp_measured, varid, imageptrs->ptrIndex[i][findex - 1]);

                if(retval != NC_NOERR) qDebug() << "error reading index_map from channel " << strmeasured << " findex = " << findex << " error = " << retval;

            }
            retval = nc_close(ncfileid);
            if (retval != NC_NOERR) qDebug() << "error closing file " << localPath;
            qDebug() << "cleaning up " << localPath;

            if(opts.copyMTGfiles)
                QFile::remove(filePath);

            emit this->progressCounter(progcounter += 1);

        }

    }

    // qDebug() << "veclatminmax length = " << veclatminmax.length();
    // for(int i = 0; i < veclatminmax.length() ; i++)
    // {
    //     qDebug() << "veclatminmax " << i << " ; max = " << veclatminmax.at(i).max << " min = " << veclatminmax.at(i).min;
    // }

    // MTGLatMinMax latminmax;
    // for(int i = 1; i < 41; i++)
    // {
    //     qDebug() << "latminmax " << i << " ; max = " << latminmax.getLatMax(i) << " min = " << latminmax.getLatMin(i);
    // }

    //    for(int i = 0; i < 40 ; i++)
    //    {
    //        if(nbr_lines_MTG[i] != imageptrs->mtg_nbr_of_rows[0][i])
    //            qDebug() << "===> imageptrs->mtg_nbr_of_rows != nbr_linesMTG";
    //    }

    qDebug() << "==> Total elapsed time charls = " << elapsed_charls;
    qDebug() << "Start Concurrent processing ...";

#ifdef CONC
    auto callbackMethod = std::bind(this->concurrentMinMaxMTG, this, std::placeholders::_1);
    QtConcurrent::blockingMap(vec, callbackMethod);
#else
    for(int i = 0; i < vec.length(); i++)
    {
        this->concurrentMinMaxMTG(this, vec[i]);
    }
#endif

    emit this->progressCounter(progcounter += 10);

    for(int i = 0; i < (this->spectrumvector.at(3).length() > 0 ? 4 : 3); i++)
    {
        stat_min[i] = 65535;
        stat_max[i] = 0;
    }

    for(int i = 0; i < (this->kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); i++) {
        for (int j = 0; j < vec.length(); j++)
        {
            quint16 val = imageptrs->mtg_stat_min[i][vec[j]-1];
            if(val != imageptrs->fillvalue[i])
            {
                if(val < stat_min[i])
                    stat_min[i] = val;
            }
            val = imageptrs->mtg_stat_max[i][vec[j]-1];
            if(val != 0)
            {
                if(val > stat_max[i])
                    stat_max[i] = val;
            }

        }
        qDebug() << QString("stat_min [%1] = %2 stat_max [%3] = %4")
                    .arg(i).arg(stat_min[i]).arg(i).arg(stat_max[i]);

    }

#ifdef CONC
    auto callbackMethod1 = std::bind(this->concurrentLUTGeoMTG, this, std::placeholders::_1);
    QtConcurrent::blockingMap(vec, callbackMethod1);
#else
    for(int i = 0; i < vec.length(); i++)
    {
        this->concurrentLUTGeoMTG(this, vec[i]);
    }
#endif

    emit this->progressCounter(progcounter += 5);

    for(int colorindex = 0; colorindex < (this->kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); colorindex++)
    {
        this->active_pixels[colorindex] = 0;
        for (int index = 0; index < vec.length(); index++)
        {
            this->active_pixels[colorindex] += imageptrs->mtg_active_pixels[colorindex][vec[index]-1];
        }
        qDebug() << QString("active_pixels[%1] = %2").arg(colorindex).arg(this->active_pixels[colorindex]);
    }

    //    for(int i = 0; i < (this->kindofimage == "VIS_IR Color" ? 3 : 1); i++)
    //    {
    //        qDebug() << QString("stat_min[%1] = %2 stat_max[%3] = %4 active_pixels[%5] = %6").arg(i).arg(stat_min[i]).arg(i).arg(stat_max[i]).arg(i).arg(this->active_pixels[i]);
    //    }

    double newscale;
    long histogram[4][4096];

    for(int colorindex = 0; colorindex < (this->kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); colorindex++)
    {
        for (int i = 0; i < 4096; i++) {
            histogram[colorindex][i] = 0;
        }
    }

    long long totpixels[4];
    for(int i = 0; i < 4; i++)
        totpixels[i] = 0;

    for(int colorindex = 0; colorindex < (this->kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); colorindex++)
    {
        for (int index = 0; index < vec.length(); index++) {
            for (int i = 0; i < 4096; i++) {
                histogram[colorindex][i] += imageptrs->mtg_histogram[colorindex][vec[index]-1][i];
                totpixels[colorindex] += imageptrs->mtg_histogram[colorindex][vec[index]-1][i];
            }
        }
        qDebug() << QString("totpixels[%1] = %2 active_pixels[%3] = %4").arg(colorindex).arg(totpixels[colorindex]).arg(colorindex).arg(this->active_pixels[colorindex]);
    }


    //    for (int j = 0; j < 4096; j++)
    //    {
    //        qDebug() << "histogram " << j << " " << histogram[0][j];
    //    }

    emit this->progressCounter(progcounter += 10);

    for(int colorindex = 0; colorindex < (this->kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); colorindex++)
    {
        //        newscale = (double)(4095.0 / (double)(this->active_pixels[colorindex] - stat_min[colorindex]));
        newscale = (double)(4095.0 / (double)(totpixels[colorindex] - stat_min[colorindex]));

        qDebug() << QString("newscale = %1 active pixels = %2 11136*11136 = %3").arg(newscale).arg(this->active_pixels[colorindex]).arg(11136*11136);


        unsigned long long sum_ch = 0;
        bool okmin, okmax;

        okmin = false;
        okmax = false;

        imageptrs->minRadianceIndex[colorindex] = 65535;
        imageptrs->maxRadianceIndex[colorindex] = 65535;

        // min/maxRadianceIndex = index of 95% ( 2.5% of 1024 = 25, 97.5% of 1024 = 997 )
        // min/maxRadianceIndex = index of 95% ( 2.5% of 4096 = 102, 97.5% of 4096 = 3993 )

        for( int i = 0; i < 4096; i++)
        {
            sum_ch += histogram[colorindex][i];
            imageptrs->lut_mtg[colorindex][i] = qRound(sum_ch * newscale);
            imageptrs->lut_mtg[colorindex][i] = (imageptrs->lut_mtg[colorindex][i] > 4095 ? 4095 : imageptrs->lut_mtg[colorindex][i]);
            if(imageptrs->lut_mtg[colorindex][i] > 102 && okmin == false)
            {
                okmin = true;
                imageptrs->minRadianceIndex[colorindex] = i;
            }
            if(imageptrs->lut_mtg[colorindex][i] > 3993 && okmax == false)
            {
                okmax = true;
                imageptrs->maxRadianceIndex[colorindex] = i;
            }
        }


        //        for (int j = 0; j < 4096; j++)
        //        {
        //            qDebug() << QString("histogram[%1][%2] = %3 LUT[%4][%5] = %6").arg(colorindex).arg(j).arg(histogram[colorindex][j])
        //                        .arg(colorindex).arg(j).arg(imageptrs->lut_mtg[colorindex][j]);
        //        }


        qDebug() << QString("minRadianceIndex [%1] = %2 maxRadianceIndex [%3] = %4 active_pixels = %5")
                    .arg(colorindex).arg(imageptrs->minRadianceIndex[colorindex]).arg(colorindex).arg(imageptrs->maxRadianceIndex[colorindex])
                    .arg(this->active_pixels[colorindex]);

    }

    if(this->kindofimage == "VIS_IR Color")
    {
        imageptrs->InitializeImageGeostationary(imageptrs->mtg_total_number_of_columns[0], imageptrs->mtg_total_number_of_rows[0]);
    }
    else
        imageptrs->InitializeImageGeostationary(imageptrs->mtg_total_number_of_columns[0], imageptrs->mtg_total_number_of_rows[0]);

    // The band decides which of the product's two grids the image sits on : the
    // solar channels land on the finer one, which the settings call the hrv pair.
    bool finegrid = imageptrs->mtg_total_number_of_columns[0] == opts.geosatellites.at(geoindex).imagewidthhrv0;
    this->COFF = finegrid ? opts.geosatellites.at(geoindex).coffhrv : opts.geosatellites.at(geoindex).coff;
    this->LOFF = finegrid ? opts.geosatellites.at(geoindex).loffhrv : opts.geosatellites.at(geoindex).loff;
    this->CFAC = finegrid ? opts.geosatellites.at(geoindex).cfachrv : opts.geosatellites.at(geoindex).cfac;
    this->LFAC = finegrid ? opts.geosatellites.at(geoindex).lfachrv : opts.geosatellites.at(geoindex).lfac;

    emit this->progressCounter(progcounter += 10);

    qDebug() << "progressCounter = " << progcounter;

    this->SetupContrastStretch( 0, 0, 1023, 255);

    if(this->spectrumvector.at(3).length() > 0)
    {
        const int nightgrid = imageptrs->mtg_total_number_of_columns[3];
        imageptrs->ptrimageGeoNight.reset(new quint16[ (size_t)nightgrid * nightgrid ]);

#ifdef CONC
        auto callbackMethod1 = std::bind(this->concurrentImageMTGNight, this, std::placeholders::_1);
        QtConcurrent::blockingMap(vec, callbackMethod1);
#else
        for(int i = 0; i < vec.length(); i++)
        {
            this->concurrentImageMTGNight(this, vec[i]);
        }
#endif
    }

    emit this->progressCounter(progcounter += 10);

#ifdef CONC
    auto callbackMethod2 = std::bind(this->concurrentImageMTG, this, std::placeholders::_1);
    QtConcurrent::blockingMap(vec, callbackMethod2);
#else
    for(int i = 0; i < vec.length(); i++)
    {
        this->concurrentImageMTG(this, vec[i]);
    }
#endif

    for(int i = 0; i < (kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); i++)
    {
        for(int j = 0; j < vec.length(); j++)
        {
            if(imageptrs->ptrMTG[i][vec[j]-1] != NULL)
            {
                delete [] imageptrs->ptrMTG[i][vec[j]-1];
                imageptrs->ptrMTG[i][vec[j]-1] = NULL;
            }
            if(imageptrs->ptrIndex[i][vec[j]-1] != NULL)
            {
                delete [] imageptrs->ptrIndex[i][vec[j]-1];
                imageptrs->ptrIndex[i][vec[j]-1] = NULL;
            }
        }
    }

    imageptrs->ptrimageGeoNight.reset();

    qDebug() << "===> The image process for concurrent took " << timer.elapsed() << "milliseconds";

    emit signalcomposefinished(kindofimage, geoindex);
    emit this->progressCounter(100);

    QApplication::restoreOverrideCursor();

    return;
}

void SegmentListGeostationary::ComposeSegmentImagenetCDFMTGInThreadConcurrent()
{
    int ncfileid;
    int grp_data;
    int grp_channel;
    int grp_measured;
    int grp_spectrum;

    int retval;
    int varid;

    float max_radiance_value_of_valid_pixels[4];
    float mean_radiance_value_of_valid_pixels[4];
    float min_radiance_value_of_valid_pixels[4];

    int ndimsp, nvarsp, ngattsp, unlimdimidp;
    //ndimsp	Pointer to location for returned number of dimensions defined for this netCDF dataset. Ignored if NULL.
    //nvarsp	Pointer to location for returned number of variables defined for this netCDF dataset. Ignored if NULL.
    //nattsp	Pointer to location for returned number of global attributes defined for this netCDF dataset. Ignored if NULL.
    //unlimdimidp	Pointer to location for returned ID of the unlimited dimension, if there is one for this netCDF dataset.
    //              If no unlimited length dimension has been defined, -1 is returned. Ignored if NULL.
    //              If there are multiple unlimited dimensions (possible only for netCDF-4 files), only a pointer to the first is returned,
    //              for backward compatibility. If you want them all, use nc_inq_unlimids().

    double geospatial_lat_min, geospatial_lat_max;

    emit this->progressCounter(10);

    nc_type rh_type;
    int rh_ndims;
    int  rh_dimids[NC_MAX_VAR_DIMS];
    int rh_natts;
    size_t xdim=0, ydim=0;
    float scale_factor[4];
    float add_offset[4];
    quint16 fillvalue[4];
    float nominal_satellite_subpoint_lon;
    bool trailfilefound = false;

    ushort end_position_row;
    ushort end_position_column;
    ushort start_position_row;
    ushort start_position_column;
    ushort total_number_of_rows;
    ushort total_number_of_columns;

    ushort index_offset;
    double gamma = opts.meteosatgamma;
    double gammafactor = 255 / pow(255, gamma);
    quint16 valgamma;
    quint16 valcontrast;


    this->progcounter = 0;

    QVector<int> vec_findex;
    QVector<QString> vec_fname;

    int geoindex = this->getGeoSatelliteIndex();

    QStringList spectrumlist = opts.geosatellites.at(geoindex).spectrumlist;

    emit this->progressCounter(progcounter);

    qDebug() << "Start SegmentListGeostationary::ComposeSegmentImagenetCDFMTGInThread1() size = " << this->segmentfilelist.size();
    qDebug() << "Spectrum vector count = " << this->spectrumvector.count() << " kindofimage = " << kindofimage;
    if(this->histogrammethod == CMB_HISTO_NONE_95)
        qDebug() << "histgrammethod = CMB_HISTO_NONE_95";
    else if(this->histogrammethod == CMB_HISTO_NONE_100)
        qDebug() << "histgrammethod = CMB_HISTO_NONE_100";
    else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
        qDebug() << "histgrammethod = CMB_HISTO_EQUALIZE";

    QElapsedTimer timer;
    timer.start();
    elapsed_charls = 0;
    timer_charls.start();


    qDebug() << "Nbr of MTG files = " << this->segmentfilelist.size();


    for(int i = 0; i < 4; i++)
    {
        imageptrs->mtg_total_number_of_columns[i] = 0;
        imageptrs->mtg_total_number_of_rows[i] = 0;
    }


    // in include file we have the following definition : quint 16 imageptrs->ptrRed[10];
    // ptrBlue and ptrGreen are not used
    //**********************************************
    // the reading of the netcdf files is sequential
    //**********************************************




    trailfilefound = false;
    if(trailfilefound == false)
    {
        for(int i = 0; i < (kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); i++)
        {
            int grid = fciGridSize(this->spectrumvector.at(i));
            imageptrs->mtg_total_number_of_columns[i] = grid;
            imageptrs->mtg_total_number_of_rows[i] = grid;
        }
    }


    progcounter += 10;
    emit this->progressCounter(10);

    QByteArray ba;

    struct latminmax {
        qreal max;
        qreal min;
    };

    QList<latminmax> veclatminmax;



    for(int j = 0; j < this->segmentfilelist.size(); j++)
    {
        if(this->segmentfilelist.at(j).contains("BODY"))
        {
            QString network_filename = this->getImagePath() + "/" + this->segmentfilelist.at(j);
            QFileInfo networkFile(network_filename);
            QString tempDir = QDir::tempPath(); // Cross-platform temp directory
            QString localPath = tempDir + "/" + networkFile.fileName();
            QString filePath;

            if(opts.copyMTGfiles)
            {
                filePath = localPath;
                // Fast copy with Qt
                QFile::remove(filePath); // Remove if exists
                if (!QFile::copy(network_filename, localPath)) {
                    // Handle error
                    qWarning() << "Failed to copy file to temp ; network_filename = " << network_filename;
                    return;
                }
            }
            else
                filePath = network_filename;

            int ind = filePath.indexOf(".nc");
            int findex = filePath.mid(ind - 4, 4).toInt();
            vec_findex.append(findex);
            vec_fname.append(filePath);

        }
    }

// #ifdef CONC
//     auto cbReadMTGfile = std::bind(this->ReadConcurrentMTGfile, this, std::placeholders::_1);
//     QtConcurrent::blockingMap(vec_fname, cbReadMTGfile);
// #else
    for(int i = 0; i < vec_findex.length(); i++)
    {
        this->ReadConcurrentMTGfile(this, vec_fname[i]);
    }
//#endif

    qDebug() << "==> Total elapsed time charls = " << elapsed_charls;
    qDebug() << "Start Concurrent processing ...";

#ifdef CONC
    auto cbMinMaxMTG = std::bind(this->concurrentMinMaxMTG, this, std::placeholders::_1);
    QtConcurrent::blockingMap(vec_findex, cbMinMaxMTG);
#else
    for(int i = 0; i < vec.length(); i++)
    {
        this->concurrentMinMaxMTG(this, vec_findex[i]);
    }
#endif

    emit this->progressCounter(progcounter += 10);

    for(int i = 0; i < (this->spectrumvector.at(3).length() > 0 ? 4 : 3); i++)
    {
        stat_min[i] = 65535;
        stat_max[i] = 0;
    }

    for(int i = 0; i < (this->kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); i++) {
        for (int j = 0; j < vec_findex.length(); j++)
        {
            quint16 val = imageptrs->mtg_stat_min[i][vec_findex[j]-1];
            if(val != imageptrs->fillvalue[i])
            {
                if(val < stat_min[i])
                    stat_min[i] = val;
            }
            val = imageptrs->mtg_stat_max[i][vec_findex[j]-1];
            if(val != 0)
            {
                if(val > stat_max[i])
                    stat_max[i] = val;
            }

        }
        qDebug() << QString("stat_min [%1] = %2 stat_max [%3] = %4")
                    .arg(i).arg(stat_min[i]).arg(i).arg(stat_max[i]);

    }

#ifdef CONC
    auto cbLUTMTG = std::bind(this->concurrentLUTGeoMTG, this, std::placeholders::_1);
    QtConcurrent::blockingMap(vec_findex, cbLUTMTG);
#else
    for(int i = 0; i < vec.length(); i++)
    {
        this->concurrentLUTGeoMTG(this, vec_findec[i]);
    }
#endif

    emit this->progressCounter(progcounter += 5);

    for(int colorindex = 0; colorindex < (this->kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); colorindex++)
    {
        this->active_pixels[colorindex] = 0;
        for (int index = 0; index < vec_findex.length(); index++)
        {
            this->active_pixels[colorindex] += imageptrs->mtg_active_pixels[colorindex][vec_findex[index]-1];
        }
        qDebug() << QString("active_pixels[%1] = %2").arg(colorindex).arg(this->active_pixels[colorindex]);
    }

    //    for(int i = 0; i < (this->kindofimage == "VIS_IR Color" ? 3 : 1); i++)
    //    {
    //        qDebug() << QString("stat_min[%1] = %2 stat_max[%3] = %4 active_pixels[%5] = %6").arg(i).arg(stat_min[i]).arg(i).arg(stat_max[i]).arg(i).arg(this->active_pixels[i]);
    //    }

    double newscale;
    long histogram[4][4096];

    for(int colorindex = 0; colorindex < (this->kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); colorindex++)
    {
        for (int i = 0; i < 4096; i++) {
            histogram[colorindex][i] = 0;
        }
    }

    long long totpixels[4];
    for(int i = 0; i < 4; i++)
        totpixels[i] = 0;

    for(int colorindex = 0; colorindex < (this->kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); colorindex++)
    {
        for (int index = 0; index < vec_findex.length(); index++) {
            for (int i = 0; i < 4096; i++) {
                histogram[colorindex][i] += imageptrs->mtg_histogram[colorindex][vec_findex[index]-1][i];
                totpixels[colorindex] += imageptrs->mtg_histogram[colorindex][vec_findex[index]-1][i];
            }
        }
        qDebug() << QString("totpixels[%1] = %2 active_pixels[%3] = %4").arg(colorindex).arg(totpixels[colorindex]).arg(colorindex).arg(this->active_pixels[colorindex]);
    }


    //    for (int j = 0; j < 4096; j++)
    //    {
    //        qDebug() << "histogram " << j << " " << histogram[0][j];
    //    }

    emit this->progressCounter(progcounter += 10);

    for(int colorindex = 0; colorindex < (this->kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); colorindex++)
    {
        //        newscale = (double)(4095.0 / (double)(this->active_pixels[colorindex] - stat_min[colorindex]));
        newscale = (double)(4095.0 / (double)(totpixels[colorindex] - stat_min[colorindex]));

        qDebug() << QString("newscale = %1 active pixels = %2 11136*11136 = %3").arg(newscale).arg(this->active_pixels[colorindex]).arg(11136*11136);


        unsigned long long sum_ch = 0;
        bool okmin, okmax;

        okmin = false;
        okmax = false;

        imageptrs->minRadianceIndex[colorindex] = 65535;
        imageptrs->maxRadianceIndex[colorindex] = 65535;

        // min/maxRadianceIndex = index of 95% ( 2.5% of 1024 = 25, 97.5% of 1024 = 997 )
        // min/maxRadianceIndex = index of 95% ( 2.5% of 4096 = 102, 97.5% of 4096 = 3993 )

        for( int i = 0; i < 4096; i++)
        {
            sum_ch += histogram[colorindex][i];
            imageptrs->lut_mtg[colorindex][i] = qRound(sum_ch * newscale);
            imageptrs->lut_mtg[colorindex][i] = (imageptrs->lut_mtg[colorindex][i] > 4095 ? 4095 : imageptrs->lut_mtg[colorindex][i]);
            if(imageptrs->lut_mtg[colorindex][i] > 102 && okmin == false)
            {
                okmin = true;
                imageptrs->minRadianceIndex[colorindex] = i;
            }
            if(imageptrs->lut_mtg[colorindex][i] > 3993 && okmax == false)
            {
                okmax = true;
                imageptrs->maxRadianceIndex[colorindex] = i;
            }
        }


        //        for (int j = 0; j < 4096; j++)
        //        {
        //            qDebug() << QString("histogram[%1][%2] = %3 LUT[%4][%5] = %6").arg(colorindex).arg(j).arg(histogram[colorindex][j])
        //                        .arg(colorindex).arg(j).arg(imageptrs->lut_mtg[colorindex][j]);
        //        }


        qDebug() << QString("minRadianceIndex [%1] = %2 maxRadianceIndex [%3] = %4 active_pixels = %5")
                    .arg(colorindex).arg(imageptrs->minRadianceIndex[colorindex]).arg(colorindex).arg(imageptrs->maxRadianceIndex[colorindex])
                    .arg(this->active_pixels[colorindex]);

    }

    if(this->kindofimage == "VIS_IR Color")
    {
        imageptrs->InitializeImageGeostationary(imageptrs->mtg_total_number_of_columns[0], imageptrs->mtg_total_number_of_rows[0]);
    }
    else
        imageptrs->InitializeImageGeostationary(imageptrs->mtg_total_number_of_columns[0], imageptrs->mtg_total_number_of_rows[0]);

    // The band decides which of the product's two grids the image sits on : the
    // solar channels land on the finer one, which the settings call the hrv pair.
    bool finegrid = imageptrs->mtg_total_number_of_columns[0] == opts.geosatellites.at(geoindex).imagewidthhrv0;
    this->COFF = finegrid ? opts.geosatellites.at(geoindex).coffhrv : opts.geosatellites.at(geoindex).coff;
    this->LOFF = finegrid ? opts.geosatellites.at(geoindex).loffhrv : opts.geosatellites.at(geoindex).loff;
    this->CFAC = finegrid ? opts.geosatellites.at(geoindex).cfachrv : opts.geosatellites.at(geoindex).cfac;
    this->LFAC = finegrid ? opts.geosatellites.at(geoindex).lfachrv : opts.geosatellites.at(geoindex).lfac;

    emit this->progressCounter(progcounter += 10);

    qDebug() << "progressCounter = " << progcounter;

    this->SetupContrastStretch( 0, 0, 1023, 255);

    if(this->spectrumvector.at(3).length() > 0)
    {
        const int nightgrid = imageptrs->mtg_total_number_of_columns[3];
        imageptrs->ptrimageGeoNight.reset(new quint16[ (size_t)nightgrid * nightgrid ]);

#ifdef CONC
        auto cbImageNight = std::bind(this->concurrentImageMTGNight, this, std::placeholders::_1);
        QtConcurrent::blockingMap(vec_findex, cbImageNight);
#else
        for(int i = 0; i < vec.length(); i++)
        {
            this->concurrentImageMTGNight(this, vec[i]);
        }
#endif
    }

    emit this->progressCounter(progcounter += 10);

#ifdef CONC
    auto cbImageMTG = std::bind(this->concurrentImageMTG, this, std::placeholders::_1);
    QtConcurrent::blockingMap(vec_findex, cbImageMTG);
#else
    for(int i = 0; i < vec.length(); i++)
    {
        this->concurrentImageMTG(this, vec[i]);
    }
#endif

    for(int i = 0; i < (kindofimage == "VIS_IR Color" ? (this->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); i++)
    {
        for(int j = 0; j < vec_findex.length(); j++)
        {
            if(imageptrs->ptrMTG[i][vec_findex[j]-1] != NULL)
            {
                delete [] imageptrs->ptrMTG[i][vec_findex[j]-1];
                imageptrs->ptrMTG[i][vec_findex[j]-1] = NULL;
            }
            if(imageptrs->ptrIndex[i][vec_findex[j]-1] != NULL)
            {
                delete [] imageptrs->ptrIndex[i][vec_findex[j]-1];
                imageptrs->ptrIndex[i][vec_findex[j]-1] = NULL;
            }
        }
    }

    imageptrs->ptrimageGeoNight.reset();

    qDebug() << "===> The image process for concurrent took " << timer.elapsed() << "milliseconds";

    emit signalcomposefinished(kindofimage, geoindex);
    emit this->progressCounter(100);

    QApplication::restoreOverrideCursor();

    return;
}

void SegmentListGeostationary::ReadConcurrentMTGfile(SegmentListGeostationary *sm, const QString &filenamepath)
{
    int ncfileid;
    int grp_data;
    int grp_channel;
    int grp_measured;
    int grp_spectrum;

    int retval;
    int varid;
    quint16 fillvalue[4];


    ushort end_position_row;
    ushort end_position_column;
    ushort start_position_row;
    ushort start_position_column;


    double geospatial_lat_min, geospatial_lat_max;
    QByteArray ba;

    if(filenamepath.contains("BODY"))
    {
        QByteArray arrayncfile;
        const char* pncfile;


        arrayncfile = filenamepath.toUtf8();
        pncfile = arrayncfile.constData();

        qDebug() << "Starting netCDF file " + filenamepath;
        int ind = filenamepath.indexOf(".nc");
        int findex = filenamepath.mid(ind - 4, 4).toInt();

        //vec.append(findex);

        retval = nc_open(pncfile, NC_NOWRITE, &ncfileid);
        if(retval != NC_NOERR) qDebug() << "error opening netCDF file " << filenamepath;

        //retval = nc_inq(ncfileid, &ndimsp, &nvarsp, &ngattsp, &unlimdimidp);
        //if(retval != NC_NOERR) qDebug() << "error nc_inq " << this->segmentfilelist.at(j);

        // if ((retval = nc_inq_varid(ncfileid, "index_offset", &varid)))
        //     ERR(retval);
        // if ((retval = nc_get_var_ushort(ncfileid, varid, &index_offset)))
        //     ERR(retval);


        retval = nc_get_att_double(ncfileid, NC_GLOBAL, "geospatial_lat_min", &geospatial_lat_min);
        if(retval != NC_NOERR) qDebug() << "error nc_get_att_double for geospatial_lat_min";

        retval = nc_get_att_double(ncfileid, NC_GLOBAL, "geospatial_lat_max", &geospatial_lat_max);
        if(retval != NC_NOERR) qDebug() << "error nc_get_att_double for geospatial_lat_max";

        qDebug() << QString("geospatial lat min = %1 lat max = %2 ").arg(geospatial_lat_min).arg(geospatial_lat_max);

        // latminmax lmm;
        // lmm.max = geospatial_lat_max;
        // lmm.min = geospatial_lat_min;
        // veclatminmax.append(lmm);

        retval = nc_inq_ncid(ncfileid, "data", &grp_data);
        if(retval != NC_NOERR) qDebug() << "error opening data group";

        for(int i = 0; i < (sm->kindofimage == "VIS_IR Color" ? (sm->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); i++)
        {
            qDebug() << "reading radiance from channel i = " << i << " spectrum = " << sm->spectrumvector.at(i);

            // QString strspectrum = this->spectrumvector.at(i);
            // ba = strspectrum.toLocal8Bit();
            // const char *c_channel = ba.data();
            // retval = nc_inq_ncid(grp_data, c_channel, &grp_spectrum);
            // if(retval != NC_NOERR) qDebug() << "error opening " << strspectrum;

            // retval = nc_inq_ncid(grp_spectrum, "measured", &grp_measured);
            // if(retval != NC_NOERR) qDebug() << "error opening " << strspectrum << "/measured";

            QString strmeasured = "/data/" + sm->spectrumvector.at(i) + "/measured";
            ba = strmeasured.toLocal8Bit();
            const char *c_measured = ba.data();

            retval = nc_inq_grp_full_ncid(ncfileid, c_measured, &grp_measured);
            if (retval != NC_NOERR) {
                qDebug() << "group '" << strmeasured << "' not found";
                nc_close(ncfileid);
                return;
            }

            // // Get variable id by name
            // retval = nc_inq_varid(grp_measured, "effective_radiance", &varid);
            // if (retval != NC_NOERR) {
            //     qDebug() << "Variable 'effective_radiance' not found";
            //     nc_close(ncfileid);
            //     return;
            // }


            // QString strspectrum = this->spectrumvector.at(i);
            // ba = strspectrum.toLocal8Bit();
            // const char *c_channel = ba.data();
            // retval = nc_inq_ncid(grp_data, c_channel, &grp_spectrum);
            // if(retval != NC_NOERR) qDebug() << "error opening " << strspectrum;

            // retval = nc_inq_ncid(grp_spectrum, "measured", &grp_measured);
            // if(retval != NC_NOERR) qDebug() << "error opening " << strspectrum << "/measured";


            if ((retval = nc_inq_varid(grp_measured, "start_position_row", &varid)))
                ERR(retval);
            if ((retval = nc_get_var_ushort(grp_measured, varid, &start_position_row)))
                ERR(retval);

            if ((retval = nc_inq_varid(grp_measured, "start_position_column", &varid)))
                ERR(retval);
            if ((retval = nc_get_var_ushort(grp_measured, varid, &start_position_column)))
                ERR(retval);

            if ((retval = nc_inq_varid(grp_measured, "end_position_row", &varid)))
                ERR(retval);
            if ((retval = nc_get_var_ushort(grp_measured, varid, &end_position_row)))
                ERR(retval);

            if ((retval = nc_inq_varid(grp_measured, "end_position_column", &varid)))
                ERR(retval);
            if ((retval = nc_get_var_ushort(grp_measured, varid, &end_position_column)))
                ERR(retval);


            if ((retval = nc_get_att_ushort(grp_measured, varid, "_FillValue", &fillvalue[i])))
                ERR(retval);
            if (retval != NC_NOERR) qDebug() << "error reading _FillValue (2605)";
            imageptrs->fillvalue[i] = fillvalue[i];
            qDebug() << QString("FillValue for color %1 = %2").arg(i).arg(fillvalue[i]);


            //                if(retval == 0 && i == 0)
            //                {
            //                    qDebug() << QString("start position row = %1 column = %2").arg(start_position_row).arg(start_position_column);
            //                    qDebug() << QString("end position row = %1 column = %2").arg(end_position_row).arg(end_position_column);
            //                    //qDebug() << QString("j = %1 findex = %2 nbr of rows = %3 column = %4").arg(j).arg(findex).arg(end_position_row - start_position_row + 1).arg(
            //                    //                end_position_column - start_position_column + 1);
            //                }

            imageptrs->mtg_start_position_row[i][findex - 1] = start_position_row;
            imageptrs->mtg_end_position_row[i][findex - 1] = end_position_row;

            imageptrs->mtg_start_position_column[i][findex -1] = start_position_column;
            imageptrs->mtg_end_position_column[i][findex - 1] = end_position_column;

            imageptrs->mtg_nbr_of_rows[i][findex - 1] = end_position_row - start_position_row + 1;
            imageptrs->mtg_nbr_of_columns[i][findex - 1] = end_position_column - start_position_column + 1;

            qDebug() << "reading effective_radiance id ";
            retval = nc_inq_varid(grp_measured, "effective_radiance", &varid);
            if(retval != NC_NOERR) qDebug() << "error opening effective radiance from channel " << strmeasured;
            qDebug() << "effective_radiance id = " << varid;

            // Get variable information
            char var_name[NC_MAX_NAME + 1];
            nc_type var_type;
            int var_ndims, var_dimids[NC_MAX_VAR_DIMS], var_natts;
            size_t dims[NC_MAX_VAR_DIMS];
            size_t total_size = 1;


            retval = nc_inq_var(grp_measured, varid, var_name, &var_type, &var_ndims, var_dimids, &var_natts);
            if(retval != NC_NOERR) qDebug() << "error nc_inq_var id = " << varid;

            for (int i = 0; i < var_ndims; i++) {
                nc_inq_dimlen(grp_measured, var_dimids[i], &dims[i]);
                total_size *= dims[i];
                qDebug() << "Dimension " << i << ": " << dims[i];
            }

            imageptrs->ptrMTG[i][findex - 1] = new quint16[total_size];
            imageptrs->ptrIndex[i][findex - 1] = new quint16[total_size];

            QString strradiance = "/data/" + sm->spectrumvector.at(i) + "/measured/effective_radiance";
            ba = strradiance.toLocal8Bit();
            const char *c_radiance = ba.data();

            if(opts.bFciDecomp)
                retval = nc_get_var_ushort(grp_measured, varid, imageptrs->ptrMTG[i][findex - 1]);
            else
                retval = sm->read_charls_compressed_ushort(pncfile, c_radiance, grp_measured,  varid, imageptrs->ptrMTG[i][findex - 1]);

            if(retval != NC_NOERR) qDebug() << "error reading effective radiance from channel " << strmeasured << " findex = " << findex << " error = " << retval;

            retval = nc_inq_varid(grp_measured, "index_map", &varid);
            if(retval != NC_NOERR) qDebug() << "error opening index_map from channel " << strmeasured;

            QString strindex_map = "/data/" + sm->spectrumvector.at(i) + "/measured/index_map";
            ba = strradiance.toLocal8Bit();
            const char *c_index_map = ba.data();

            if(opts.bFciDecomp)
                retval = nc_get_var_ushort(grp_measured, varid, imageptrs->ptrIndex[i][findex - 1]);
            else
                retval = sm->read_charls_compressed_ushort(pncfile, c_index_map, grp_measured, varid, imageptrs->ptrIndex[i][findex - 1]);

            if(retval != NC_NOERR) qDebug() << "error reading index_map from channel " << strmeasured << " findex = " << findex << " error = " << retval;

        }
        retval = nc_close(ncfileid);
        if (retval != NC_NOERR) qDebug() << "error closing file " << filenamepath;
        qDebug() << "cleaning up " << filenamepath;

        if(opts.copyMTGfiles)
            QFile::remove(filenamepath);

        emit sm->progressCounter(sm->progcounter += 1);

    }


    return;
}

int SegmentListGeostationary::concurrentMinMaxMTG(SegmentListGeostationary *sm, const int &index)
{

    //qDebug() << "concurrentMinMaxMTG for index = " << index;

    for(int j = 0; j < (sm->kindofimage == "VIS_IR Color" ? (sm->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); j++)
    {
        sm->CalculateMinMaxMTG(j, index);
    }


    return(index);

}

int SegmentListGeostationary::concurrentLUTGeoMTG(SegmentListGeostationary *sm, const int &index)
{
    for(int j = 0; j < (sm->kindofimage == "VIS_IR Color" ? (sm->spectrumvector.at(3).length() > 0 ? 4 : 3) : 1); j++)
    {
        sm->CalculateLUTGeoMTGConcurrent(j, index);
    }

    return(index);
}

int SegmentListGeostationary::concurrentImageMTG(SegmentListGeostationary *sm, const int &index)
{
    sm->CalculateImageMTGConcurrent(index);
    return(index);
}

int SegmentListGeostationary::concurrentImageMTGNight(SegmentListGeostationary *sm, const int &index)
{
    sm->CalculateImageMTGConcurrentNight(index);
    return(index);
}

QString SegmentListGeostationary::concurrentReadMTGfile(SegmentListGeostationary *sm, const QString &filename)
{
    sm->ReadConcurrentMTGfile(sm, filename);
    return(filename);
}


void SegmentListGeostationary::CalculateLUTGeo(int colorindex)
{
    qDebug() << "start SegmentListGeostationary::CalculateLUTGeo()";
    long histogram[1024];

    for (int j = 0; j < 1024; j++)
    {
        histogram[j] = 0;
    }

    quint16 pixel;
    for (int line = 0; line < number_of_lines; line++)
    {
        for (int pixelx = 0; pixelx < number_of_columns; pixelx++)
        {
            if(colorindex == 0)
                pixel = *(imageptrs->ptrRed[0] + line * number_of_columns + pixelx);
            else if(colorindex == 1)
                pixel = *(imageptrs->ptrGreen[0] + line * number_of_columns + pixelx);
            else if(colorindex == 2)
                pixel = *(imageptrs->ptrBlue[0] + line * number_of_columns + pixelx);
            else
                pixel = 0;


            quint16 indexout = (quint16)qMin(qMax(qRound(1023.0 * (float)(pixel - this->stat_min[colorindex])/(float)(this->stat_max[colorindex] - this->stat_min[colorindex])), 0), 1023);
            histogram[indexout]++;
        }
    }


    //    for(int i = 0; i < 1024; i++)
    //    {
    //        qDebug() << QString("stats_ch[0][%1] = %2 ; stats_norm_ch[0][%3] = %4").arg(i).arg(stats_ch[0][i]).arg(i).arg(stats_norm_ch[0][i]);
    //    }


    // float scale = 256.0 / (NbrOfSegmentLinesSelected() * earth_views);    // scale factor ,so the values in LUT are from 0 to MAX_VALUE
    double newscale = (double)(1024.0 / this->active_pixels[colorindex]);

    qDebug() << QString("newscale = %1 active pixels = %2").arg(newscale).arg(this->active_pixels[colorindex]);

    unsigned long long sum_ch = 0;

    bool okmin, okmax;

    okmin = false;
    okmax = false;

    // min/maxRadianceIndex = index of 95% ( 2.5% of 1024 = 25, 97.5% of 1024 = 997 )
    for( int i = 0; i < 1024; i++)
    {
        sum_ch += histogram[i];
        imageptrs->lut_ch[colorindex][i] = (quint16)((double)sum_ch * newscale);
        imageptrs->lut_ch[colorindex][i] = ( imageptrs->lut_ch[colorindex][i] > 1023 ? 1023 : imageptrs->lut_ch[colorindex][i]);
        if(imageptrs->lut_ch[colorindex][i] > 25 && okmin == false)
        {
            okmin = true;
            imageptrs->minRadianceIndex[colorindex] = i;
        }
        if(imageptrs->lut_ch[colorindex][i] > 997 && okmax == false)
        {
            okmax = true;
            imageptrs->maxRadianceIndex[colorindex] = i;
        }
    }


    //    for(int i = 0; i < 1024; i++)
    //    {
    //        qDebug() << QString("stats_ch[0][%1] = %2 lut_ch[0][%3] = %4").arg(i).arg(stats_ch[0][i]).arg(i).arg(imageptrs->lut_ch[0][i]);
    //    }


    qDebug() << QString("minRadianceIndex [%1] = %2 maxRadianceIndex [%3] = %4").arg(colorindex).arg(imageptrs->minRadianceIndex[colorindex]).arg(colorindex).arg(imageptrs->maxRadianceIndex[colorindex]);
}

void SegmentListGeostationary::equalizeHistogram(quint16* pdata, int width, int height, int max_val = 1023)
{
    int total = width*height;
    int n_bins = max_val + 1;

    // Compute histogram
    std::vector<int> hist(n_bins, 0);
    for (int i = 0; i < total; ++i) {
        hist[pdata[i]]++;
    }

    // Build LUT from cumulative histrogram

    // Find first non-zero bin
    int i = 0;
    while (!hist[i]) ++i;

    if (hist[i] == total) {
        for (int j = 0; j < total; ++j) {
            pdata[j] = i;
        }
        return;
    }

    // Compute scale
    float scale = (n_bins - 1.f) / (total - hist[i]);

    // Initialize lut
    std::vector<int> lut(n_bins, 0);
    i++;

    int sum = 0;
    for (; i < hist.size(); ++i) {
        sum += hist[i];
        // the value is saturated in range [0, max_val]
        lut[i] = std::max(0, std::min(int(round(sum * scale)), max_val));
    }



    // Apply equalization
    for (int i = 0; i < total; ++i) {
        pdata[i] = lut[pdata[i]];
    }
}

void SegmentListGeostationary::equalizeHistogram(quint16* pdata, int width, int height, int colorindex, quint16 fillvalue, int max_val)
{
    int total = width*height;
    int n_bins = max_val + 1;
    int active_pixels = 0;
    // Compute histogram
    std::vector<int> hist(n_bins, 0);
    for (int i = 0; i < total; ++i) {
        if(pdata[i] != fillvalue)
        {
            hist[pdata[i]]++;
            active_pixels++;
        }
    }

    // Build LUT from cumulative histrogram

    // Find first non-zero bin
    int i = 0;
    while (!hist[i]) ++i;

    if (hist[i] == total) {
        for (int j = 0; j < total; ++j) {
            pdata[j] = i;
        }
        return;
    }

    // Compute scale
    float scale = (n_bins - 1.f) / (active_pixels - hist[i]);

    i++;

    bool okmin = false;
    bool okmax = false;
    int sum = 0;
    for (; i < hist.size(); ++i) {
        sum += hist[i];
        // the value is saturated in range [0, max_val]
        imageptrs->lut_ch[colorindex][i] = std::max(0, std::min(int(round(sum * scale)), max_val));
        if(imageptrs->lut_ch[colorindex][i] > 25 && okmin == false)
        {
            okmin = true;
            imageptrs->minRadianceIndex[colorindex] = i;
        }
        if(imageptrs->lut_ch[colorindex][i] > 997 && okmax == false)
        {
            okmax = true;
            imageptrs->maxRadianceIndex[colorindex] = i;
        }

    }

    qDebug() << QString("minRadianceIndex [%1] = %2 maxRadianceIndex [%3] = %4").arg(colorindex).arg(imageptrs->minRadianceIndex[colorindex]).arg(colorindex).arg(imageptrs->maxRadianceIndex[colorindex]);

    //    for(int i = 0; i < 1024; i++)
    //    {
    //        qDebug() << QString("lut[%1] = %2").arg(i).arg(imageptrs->lut_ch[colorindex][i]);
    //    }


    // Apply equalization
    //    for (int i = 0; i < total; ++i) {
    //        pdata[i] = lut[pdata[i]];
    //    }
}

void SegmentListGeostationary::CalculateLUTGeo(int colorindex, quint16 *ptr, quint16 fillvalue)
{
    qDebug() << QString("start CalculateLUTGeo colorindex = %1").arg(colorindex);

    long histogram[1024];

    for (int j = 0; j < 1024; j++)
    {
        histogram[j] = 0;
    }

    quint16 pixel;
    for (int line = 0; line < opts.geosatellites[geoindex].imageheight; line++)
    {
        for (int pixelx = 0; pixelx < opts.geosatellites[geoindex].imagewidth; pixelx++)
        {
            pixel = ptr[line * opts.geosatellites[geoindex].imagewidth + pixelx];
            if(pixel != fillvalue && pixel > 25)
            {
                quint16 indexout = (quint16)qMin(qMax(qRound(1023.0 * (float)(pixel - this->stat_min[colorindex])/(float)(this->stat_max[colorindex] - this->stat_min[colorindex])), 0), 1023);
                //quint16 indexout = pixel;
                histogram[indexout]++;
            }
        }
    }

    //    if(colorindex == 0)
    //    {
    //        for (int j = 0; j < 1024; j++)
    //        {
    //            qDebug() << QString("histogram[%1] = %2").arg(j).arg(histogram[j]);
    //        }
    //    }

    //double newscale = (double)(1024.0 / (3712*3712));    // scale factor ,so the values in LUT are from 0 to MAX_VALUE
    double newscale = (double)(1024.0 / (double)this->active_pixels[colorindex]);

    qDebug() << QString("newscale = %1 active pixels = %2").arg(newscale).arg(this->active_pixels[colorindex]);

    unsigned long long sum_ch = 0;
    bool okmin, okmax;

    okmin = false;
    okmax = false;

    // min/maxRadianceIndex = index of 95% ( 2.5% of 1024 = 25, 97.5% of 1024 = 997 )
    for( int i = 0; i < 1024; i++)
    {
        sum_ch += histogram[i];
        //imageptrs->lut_ch[colorindex][i] = (quint16)((double)sum_ch * newscale);
        imageptrs->lut_ch[colorindex][i] = (quint16)((double)sum_ch * newscale);
        imageptrs->lut_ch[colorindex][i] = (imageptrs->lut_ch[colorindex][i] > 1023 ? 1023 : imageptrs->lut_ch[colorindex][i]);
        //        qDebug() << QString("stats_ch[0][%1] = %2 lut_ch[0][%3] = %4").arg(i).arg(stats_ch[0][i]).arg(i).arg(imageptrs->lut_ch[0][i]);
        if(imageptrs->lut_ch[colorindex][i] > 25 && okmin == false)
        {
            okmin = true;
            imageptrs->minRadianceIndex[colorindex] = i;
        }
        if(imageptrs->lut_ch[colorindex][i] > 997 && okmax == false)
        {
            okmax = true;
            imageptrs->maxRadianceIndex[colorindex] = i;
        }
        //        if(colorindex == 0)
        //            qDebug() << QString("lut_ch %1 = %2").arg(i).arg(imageptrs->lut_ch[colorindex][i]);
    }

    if(okmax == false)
    {
        for(int i = 1023; i > -1; i--)
        {
            if(imageptrs->lut_ch[colorindex][i] > imageptrs->lut_ch[colorindex][i-1])
            {
                imageptrs->maxRadianceIndex[colorindex] = i;
                break;
            }
        }
    }

    qDebug() << QString("minRadianceIndex [%1] = %2 maxRadianceIndex [%3] = %4").arg(colorindex).arg(imageptrs->minRadianceIndex[colorindex]).arg(colorindex).arg(imageptrs->maxRadianceIndex[colorindex]);
}

void SegmentListGeostationary::CalculateLUTGeoMTG(int colorindex)
{
    qDebug() << "start SegmentListGeostationary::CalculateLUTGeoMTG()";
    long histogram[1024];

    for (int j = 0; j < 1024; j++)
    {
        histogram[j] = 0;
    }

    quint16 pixel;
    for (int line = 0; line < imageptrs->mtg_total_number_of_rows[0]; line++)
    {
        for (int pixelx = 0; pixelx < imageptrs->mtg_total_number_of_columns[0]; pixelx++)
        {
            if(colorindex == 0)
                pixel = *(imageptrs->ptrRed[0] + line * imageptrs->mtg_total_number_of_columns[0] + pixelx);
            else if(colorindex == 1)
                pixel = *(imageptrs->ptrRed[1] + line * imageptrs->mtg_total_number_of_columns[0] + pixelx);
            else if(colorindex == 2)
                pixel = *(imageptrs->ptrRed[2] + line * imageptrs->mtg_total_number_of_columns[0] + pixelx);
            else
                pixel = imageptrs->fillvalue[colorindex];

            if(pixel != imageptrs->fillvalue[colorindex])
            {
                quint16 indexout = (quint16)qMin(qMax(qRound(1023.0 * (float)(pixel - this->stat_min[colorindex])/(float)(this->stat_max[colorindex] - this->stat_min[colorindex])), 0), 1023);
                //quint16 indexout = pixel;
                histogram[indexout]++;
            }
        }
    }

    //    for (int j = 0; j < 4096; j=j+20)
    //    {
    //        qDebug() << "histogram " << j << " " << histogram[j];
    //    }


    // float scale = 256.0 / (NbrOfSegmentLinesSelected() * earth_views);    // scale factor ,so the values in LUT are from 0 to MAX_VALUE
    double newscale = (double)(1024.0 / (double)this->active_pixels[colorindex]);

    qDebug() << QString("newscale = %1 active pixels = %2").arg(newscale).arg(this->active_pixels[colorindex]);

    unsigned long long sum_ch = 0;
    bool okmin, okmax;

    okmin = false;
    okmax = false;

    // min/maxRadianceIndex = index of 95% ( 2.5% of 1024 = 25, 97.5% of 1024 = 997 )
    // min/maxRadianceIndex = index of 95% ( 2.5% of 4096 = 102, 97.5% of 4096 = 3993 )
    for( int i = 0; i < 1024; i++)
    {
        sum_ch += histogram[i];
        imageptrs->lut_ch[colorindex][i] = (quint16)((double)sum_ch * newscale);
        imageptrs->lut_ch[colorindex][i] = ( imageptrs->lut_ch[colorindex][i] > 1023 ? 1023 : imageptrs->lut_ch[colorindex][i]);
        if(imageptrs->lut_ch[colorindex][i] > 25 && okmin == false)
        {
            okmin = true;
            imageptrs->minRadianceIndex[colorindex] = i;
        }
        if(imageptrs->lut_ch[colorindex][i] > 997 && okmax == false)
        {
            okmax = true;
            imageptrs->maxRadianceIndex[colorindex] = i;
        }
    }

    qDebug() << QString("minRadianceIndex [%1] = %2 maxRadianceIndex [%3] = %4").arg(colorindex).arg(imageptrs->minRadianceIndex[colorindex]).arg(colorindex).arg(imageptrs->maxRadianceIndex[colorindex]);
}



void SegmentListGeostationary::CalculateLUTGeoMTGConcurrent(int colorindex, int index)
{

    //qDebug() << "start SegmentListGeostationary::CalculateLUTGeoMTGConcurrent() colorindex = " << colorindex << " index = " << index;

    //assert(colorindex == 0);

    quint16 *ptr = imageptrs->ptrMTG[colorindex][index-1];

    for (int j = 0; j < 4096; j++)
    {
        imageptrs->mtg_histogram[colorindex][index-1][j] = 0;
    }

    quint16 pixel;
    for (int line = 0; line < imageptrs->mtg_nbr_of_rows[colorindex][index-1]; line++)
    {
        for (int pixelx = 0; pixelx < imageptrs->mtg_nbr_of_columns[colorindex][index-1]; pixelx++)
        {
            pixel = ptr[line * imageptrs->mtg_nbr_of_columns[colorindex][index-1] + pixelx];
            if(pixel != imageptrs->fillvalue[colorindex])
            {
                //quint16 indexout = (quint16)qMin(qMax(qRound(4095.0 * (float)(pixel - this->stat_min[colorindex]) /
                //                      (float)(this->stat_max[colorindex] - this->stat_min[colorindex])), 0), 4095);
                quint16 indexout = qMin(pixel, (quint16)4095);
                imageptrs->mtg_histogram[colorindex][index-1][indexout]++;
            }
        }
    }

    return;

}

void SegmentListGeostationary::CalculateImageMTGConcurrent(int index)
{
    quint16 pixel[4];
    quint16 indexoutpixel[4];
    quint16 pixelout[4];
    QRgb *row_col;
    QImage *im;
    quint16 valgamma;
    quint8 valcontrast;
    double gamma = opts.meteosatgamma;
    double gammafactor = 1023 / pow(1023, gamma);

    im = imageptrs->ptrimageGeostationary;

    Vector3 solar_vector;
    Vector3 vel;
    QObserver observer;
    QSgp4Date dat;
    QGeodetic qgeo;
    QTopocentric qtopo;

    double elev;
    double twilight = 12.0;

    int year, month, day, hours, minutes;
    year = this->filedatestring.mid(0, 4).toInt();
    month = this->filedatestring.mid(4, 2).toInt();
    day = this->filedatestring.mid(6, 2).toInt();
    hours = this->filedatestring.mid(8, 2).toInt();
    minutes = this->filedatestring.mid(10, 2).toInt();

    pixgeoConversion pixconv;

    double sub_lon = opts.geosatellites[geoindex].longitude;

    long coff = opts.geosatellites[geoindex].coffhrv;
    long loff = opts.geosatellites[geoindex].loffhrv;
    double cfac = opts.geosatellites[geoindex].cfachrv;
    double lfac = opts.geosatellites[geoindex].lfachrv;

    double latitude, longitude;
    int ret = 0;

    int linelocal = 0;

    //    2024-02-27 18:30:26.047 Debug: "start position row = 1 column = 1"
    //    2024-02-27 18:30:26.047 Debug: "end position row = 278 column = 11136"

    //    2024-02-27 18:33:14.782 Debug: "start position row = 1 column = 1"
    //    2024-02-27 18:33:14.782 Debug: "end position row = 139 column = 5568"

    long count_error = 0;

    for(int line = imageptrs->mtg_start_position_row[0][index-1] - 1; line < imageptrs->mtg_end_position_row[0][index-1]; line++)
    {
        row_col = (QRgb*)im->scanLine(imageptrs->mtg_total_number_of_rows[0] - 1 - line);

        for (int pixelx = imageptrs->mtg_start_position_column[0][index-1] - 1; pixelx < imageptrs->mtg_end_position_column[0][index-1]; pixelx++)
        {
            for(int colorindex = 0; colorindex < (this->kindofimage == "VIS_IR Color" ? 3 : 1); colorindex++)
            {
                //                if(colorindex < 3)
                pixel[colorindex] = *(imageptrs->ptrMTG[colorindex][index-1] + (imageptrs->mtg_nbr_of_columns[colorindex][index-1] * linelocal) + pixelx);
                //                else
                //                {
                //                    long tot = 5568 * (linelocal/2) + (int)(pixelx/2);
                //                    long nbr_rows_per_segment = imageptrs->mtg_end_position_row[3][index-1] - imageptrs->mtg_start_position_row[3][index-1] + 1;
                //                    if(nbr_rows_per_segment * 5568 < tot)
                //                    {
                //                        count_error++;
                //                    }
                //                }

                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(pixel[colorindex] != imageptrs->fillvalue[colorindex])
                    {
                        indexoutpixel[colorindex] = (quint16)qMin(qMax(qRound(1023.0 * (float)(pixel[colorindex] - imageptrs->minRadianceIndex[colorindex] ) / (float)(imageptrs->maxRadianceIndex[colorindex] - imageptrs->minRadianceIndex[colorindex])), 0), 1023);
                        valgamma = pow( indexoutpixel[colorindex], gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        pixelout[colorindex] = (valcontrast);
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(pixel[colorindex] != imageptrs->fillvalue[colorindex])
                    {
                        indexoutpixel[colorindex] = (quint16)qMin(qMax(qRound(1023.0 * (float)(pixel[colorindex] - this->stat_min[colorindex] ) / (float)(this->stat_max[colorindex] - this->stat_min[colorindex])), 0), 1023);
                        valgamma = pow( indexoutpixel[colorindex], gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        pixelout[colorindex] = (valcontrast);
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( pixel[colorindex] != imageptrs->fillvalue[colorindex])
                    {
                        quint16 val = (quint16)qMin(qMax(qRound(4095.0 * (float)(pixel[colorindex] - this->stat_min[colorindex] ) / (float)(this->stat_max[colorindex] - this->stat_min[colorindex])), 0), 1023);
                        indexoutpixel[colorindex] = (quint16)(qMin(qMax((int)imageptrs->lut_mtg[colorindex][val], 0), 4095));
                        valgamma = pow( indexoutpixel[colorindex]/4, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        pixelout[colorindex] = (valcontrast);
                    }
                }
            }

            if(this->spectrumvector.at(3).length() > 0)
            {
                pixelout[3] = imageptrs->ptrimageGeoNight[(size_t)imageptrs->mtg_total_number_of_columns[3] * (line/2) + (int)(pixelx/2)];
            }

            if(this->kindofimage == "VIS_IR")
            {
                if(pixel[0] != imageptrs->fillvalue[0])
                {
                    pixelout[0] = quint16(this->inversevector[0] ? (255 - pixelout[0]) : pixelout[0]);
                    pixelout[1] = pixelout[0];
                    pixelout[2] = pixelout[0];
                    row_col[pixelx] = qRgb(pixelout[0], pixelout[1], pixelout[2]);

                }
                else
                {
                    row_col[pixelx] = qRgb(0, 0, 0);
                }

                // if(line == 0 || line == 1 || line == 3 || line == imageptrs->mtg_end_position_row[0][0] - 1)
                // {
                //     row_col[pixelx] = qRgb(255, 0 , 0);
                // }


            }
            else if(this->kindofimage == "VIS_IR Color")
            {
                if(this->spectrumvector.at(3).length() > 0)
                {
                    if(pixel[0] != imageptrs->fillvalue[0])
                    {
                        ret = pixconv.pixcoord2geocoord(sub_lon, pixelx, opts.geosatellites[geoindex].imageheighthrv0 - 1 - line, coff, loff, cfac, lfac, &latitude, &longitude);

                        if(ret > -1)
                        {
                            observer.SetLocation(latitude, longitude, 0.0);
                            dat.Set(year, month, day, hours, minutes, 0, true);
                            QSun::Calculate_Solar_Position(dat.Julian(), &solar_vector);
                            QEci qeci(solar_vector, vel, dat);
                            qtopo = observer.GetLookAngle(qeci);
                            elev = qtopo.elevation * 180.0/PIE;


                            if(elev <= 0.0)
                            {
                                row_col[pixelx] = qRgb(pixelout[3], pixelout[3], pixelout[3]);
                                //row_col[pixelx] = qRgb(255, 0, 0);
                            }
                            else if(elev > 0.0 && elev < twilight)
                            {
                                int percentday = (int)(100.0 * elev / twilight);
                                int percentnight = 100 - percentday;
                                int red = (percentday*pixelout[0] + percentnight*pixelout[3])/100;
                                red = (red > 255 ? 255 : red);

                                int green = (percentday*pixelout[1] + percentnight*pixelout[3])/100;
                                green = (green > 255 ? 255 : green);

                                int blue = (percentday*pixelout[2] + percentnight*pixelout[3])/100;
                                blue = (blue > 255 ? 255 : blue);

                                row_col[pixelx] = qRgb(red, green, blue);
                            }
                            else
                            {
                                pixelout[0] = quint16(this->inversevector[0] ? (255 - pixelout[0]) : pixelout[0]);
                                pixelout[1] = quint16(this->inversevector[1] ? (255 - pixelout[1]) : pixelout[1]);
                                pixelout[2] = quint16(this->inversevector[2] ? (255 - pixelout[2]) : pixelout[2]);
                                row_col[pixelx] = qRgb(pixelout[0], pixelout[1], pixelout[2]);
                            }

                        }
                    }
                }
                else
                {
                    if(pixel[0] != imageptrs->fillvalue[0])
                    {
                        pixelout[0] = quint16(this->inversevector[0] ? (255 - pixelout[0]) : pixelout[0]);
                        pixelout[1] = quint16(this->inversevector[1] ? (255 - pixelout[1]) : pixelout[1]);
                        pixelout[2] = quint16(this->inversevector[2] ? (255 - pixelout[2]) : pixelout[2]);
                        if(pixelout[0] < 256 && pixelout[1] < 256 && pixelout[2] < 256)
                            row_col[pixelx] = qRgb(pixelout[0], pixelout[1], pixelout[2]);
                        else
                            row_col[pixelx] = qRgb(255, 0, 0);
                    }
                }
            }
        }

        linelocal++;
    }

    //    qDebug() << QString("====> count_error for index %1 = %2 start_pos_row[0] = %3 end_pos_row[0] = %4 start_pos_row[3] = %5 end_pos_row[3] = %6  tot[0] = %7 tot[3] = %8")
    //                .arg(index).arg(count_error).arg(imageptrs->mtg_start_position_row[0][index - 1]).arg(imageptrs->mtg_end_position_row[0][index - 1])
    //            .arg(imageptrs->mtg_start_position_row[3][index - 1]).arg(imageptrs->mtg_end_position_row[3][index - 1])
    //            .arg(imageptrs->mtg_end_position_row[0][index - 1] - imageptrs->mtg_start_position_row[0][index - 1] + 1)
    //            .arg(imageptrs->mtg_end_position_row[3][index - 1] - imageptrs->mtg_start_position_row[3][index - 1] + 1);

}

void SegmentListGeostationary::CalculateImageMTGConcurrentNight(int index)
{
    quint16 pixel;
    quint16 indexoutpixel;
    int linelocal = 0;
    quint16 valgamma;
    quint8 pixelout;
    double gamma = opts.meteosatgamma;
    double gammafactor = 1023 / pow(1023, gamma);

    if(this->spectrumvector.at(3).length() > 0)
    {
        for(int line = imageptrs->mtg_start_position_row[3][index-1] - 1; line < imageptrs->mtg_end_position_row[3][index-1]; line++)
        {
            for (int pixelx = imageptrs->mtg_start_position_column[3][index-1] - 1; pixelx < imageptrs->mtg_end_position_column[3][index-1]; pixelx++)
            {
                pixel = *(imageptrs->ptrMTG[3][index-1] + ((imageptrs->mtg_nbr_of_columns[3][index-1]) * linelocal) + pixelx);

                if(pixel != imageptrs->fillvalue[3])
                {
                    if(this->histogrammethod == CMB_HISTO_NONE_95)
                    {
                        if(pixel != imageptrs->fillvalue[3])
                        {
                            indexoutpixel = (quint16)qMin(qMax(qRound(1023.0 * (float)(pixel - imageptrs->minRadianceIndex[3] ) / (float)(imageptrs->maxRadianceIndex[3] - imageptrs->minRadianceIndex[3])), 0), 1023);
                            valgamma = pow( indexoutpixel, gamma) * gammafactor;
                            if (valgamma > 1023)
                                valgamma = 1023;

                            pixelout = ContrastStretch(valgamma);
                        }
                    }
                    else if(this->histogrammethod == CMB_HISTO_NONE_100)
                    {
                        if(pixel != imageptrs->fillvalue[3])
                        {
                            indexoutpixel = (quint16)qMin(qMax(qRound(1023.0 * (float)(pixel - this->stat_min[3] ) / (float)(this->stat_max[3] - this->stat_min[3])), 0), 1023);
                            valgamma = pow( indexoutpixel, gamma) * gammafactor;
                            if (valgamma > 1023)
                                valgamma = 1023;

                            pixelout = ContrastStretch(valgamma);
                        }
                    }
                    else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                    {
                        if( pixel != imageptrs->fillvalue[3])
                        {
                            quint16 val = (quint16)qMin(qMax(qRound(4095.0 * (float)(pixel - this->stat_min[3] ) / (float)(this->stat_max[3] - this->stat_min[3])), 0), 4095);
                            indexoutpixel = (quint16)(qMin(qMax((int)imageptrs->lut_mtg[3][val], 0), 4095));
                            valgamma = pow( indexoutpixel/4, gamma) * gammafactor;
                            if (valgamma > 1023)
                                valgamma = 1023;

                            pixelout = ContrastStretch(valgamma);
                        }
                    }

                    pixelout = quint16(this->inversevector[3] ? (255 - pixelout) : pixelout);
                    imageptrs->ptrimageGeoNight[(size_t)line * imageptrs->mtg_total_number_of_columns[3] + pixelx] = pixelout;
                }

            }
            linelocal++;
        }
    }
}

void SegmentListGeostationary::CalculateImageMTGConcurrentAlt(int index)
{
    quint16 pixel[4];
    quint16 indexoutpixel[4];
    quint8 pixelout[4];
    QRgb *row_col_geo;
    QRgb *row_col_night;
    QRgb *row_col_night_scaled;
    QImage *im_geo;
    QImage *im_night;
    quint16 valgamma;
    quint8 valcontrast;
    double gamma = opts.meteosatgamma;
    double gammafactor = 1023 / pow(1023, gamma);

    im_geo = imageptrs->ptrimageGeostationary;

    QImage im_night_scaled;

    Vector3 solar_vector;
    Vector3 vel;
    QObserver observer;
    QSgp4Date dat;
    QGeodetic qgeo;
    QTopocentric qtopo;

    double elev;
    double twilight = 15.0;

    int year, month, day, hours, minutes;
    year = this->filedatestring.mid(0, 4).toInt();
    month = this->filedatestring.mid(4, 2).toInt();
    day = this->filedatestring.mid(6, 2).toInt();
    hours = this->filedatestring.mid(8, 2).toInt();
    minutes = this->filedatestring.mid(10, 2).toInt();

    pixgeoConversion pixconv;

    double sub_lon = opts.geosatellites[geoindex].longitude;

    long coff = opts.geosatellites[geoindex].coffhrv;
    long loff = opts.geosatellites[geoindex].loffhrv;
    double cfac = opts.geosatellites[geoindex].cfachrv;
    double lfac = opts.geosatellites[geoindex].lfachrv;

    double latitude, longitude;
    int ret;

    int linelocal = 0;
    int linelocal_night = 0;

    //    2024-02-27 18:30:26.047 Debug: "start position row = 1 column = 1"
    //    2024-02-27 18:30:26.047 Debug: "end position row = 278 column = 11136"

    //    2024-02-27 18:33:14.782 Debug: "start position row = 1 column = 1"
    //    2024-02-27 18:33:14.782 Debug: "end position row = 139 column = 5568"

    /*
    if(this->spectrumvector.at(3).length() > 0)
    {
        im_night = imageptrs->ptrimageGeostationaryNight;

        qDebug() << "index = " << index << " im_night width = " << im_night->width() << " height = " << im_night->height();

        for(int line = imageptrs->mtg_start_position_row[3][index-1] - 1; line < imageptrs->mtg_end_position_row[3][index-1]; line++)
        {
            row_col_night = (QRgb*)im_night->scanLine(imageptrs->mtg_total_number_of_rows[3] - 1 - line);

            for (int pixelx = imageptrs->mtg_start_position_column[3][index-1] - 1; pixelx < imageptrs->mtg_end_position_column[3][index-1]; pixelx++)
            {
                pixel[3] = *(imageptrs->ptrMTG[3][index-1] + ((imageptrs->mtg_nbr_of_columns[3][index-1]) * linelocal_night) + pixelx);

                if(pixel[3] != imageptrs->fillvalue[3])
                {
                    if(this->histogrammethod == CMB_HISTO_NONE_95)
                    {
                        if(pixel[3] != imageptrs->fillvalue[3])
                        {
                            indexoutpixel[3] = (quint16)qMin(qMax(qRound(1023.0 * (float)(pixel[3] - imageptrs->minRadianceIndex[3] ) / (float)(imageptrs->maxRadianceIndex[3] - imageptrs->minRadianceIndex[3])), 0), 1023);
                            valgamma = pow( indexoutpixel[3], gamma) * gammafactor;
                            if (valgamma > 1023)
                                valgamma = 1023;

                            valcontrast = ContrastStretch(valgamma);
                            pixelout[3] = (valcontrast);
                        }
                    }
                    else if(this->histogrammethod == CMB_HISTO_NONE_100)
                    {
                        if(pixel[3] != imageptrs->fillvalue[3])
                        {
                            indexoutpixel[3] = (quint16)qMin(qMax(qRound(1023.0 * (float)(pixel[3] - this->stat_min[3] ) / (float)(this->stat_max[3] - this->stat_min[3])), 0), 1023);
                            valgamma = pow( indexoutpixel[3], gamma) * gammafactor;
                            if (valgamma > 1023)
                                valgamma = 1023;

                            valcontrast = ContrastStretch(valgamma);
                            pixelout[3] = (valcontrast);
                        }
                    }
                    else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                    {
                        if( pixel[3] != imageptrs->fillvalue[3])
                        {
                            quint16 val = (quint16)qMin(qMax(qRound(4095.0 * (float)(pixel[3] - this->stat_min[3] ) / (float)(this->stat_max[3] - this->stat_min[3])), 0), 4095);
                            indexoutpixel[3] = (quint16)(qMin(qMax((int)imageptrs->lut_mtg[3][val], 0), 4095));
                            valgamma = pow( indexoutpixel[3]/4, gamma) * gammafactor;
                            if (valgamma > 1023)
                                valgamma = 1023;

                            valcontrast = ContrastStretch(valgamma);
                            pixelout[3] = (valcontrast);
                        }
                    }

                    pixelout[3] = quint16(this->inversevector[3] ? (255 - pixelout[3]) : pixelout[3]);
                    row_col_night[pixelx] = qRgb(pixelout[3], pixelout[3], pixelout[3]);
                }

            }
            linelocal_night++;
        }

        im_night_scaled = im_night->scaledToWidth( 11136, Qt::SmoothTransformation );
    }

*/

    for(int line = imageptrs->mtg_start_position_row[0][index-1] - 1; line < imageptrs->mtg_end_position_row[0][index-1]; line++)
    {
        row_col_geo = (QRgb*)im_geo->scanLine(imageptrs->mtg_total_number_of_rows[0] - 1 - line);

        if(this->spectrumvector.at(3).length() > 0)
            row_col_night_scaled = (QRgb*)im_night_scaled.scanLine(imageptrs->mtg_total_number_of_rows[0] - 1 - line);

        for (int pixelx = imageptrs->mtg_start_position_column[0][index-1] - 1; pixelx < imageptrs->mtg_end_position_column[0][index-1]; pixelx++)
        {
            for(int colorindex = 0; colorindex < (this->kindofimage == "VIS_IR Color" ? 3 : 1); colorindex++)
            {
                pixel[colorindex] = *(imageptrs->ptrMTG[colorindex][index-1] + ((imageptrs->mtg_nbr_of_columns[colorindex][index-1]) * linelocal) + pixelx);


                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(pixel[colorindex] != imageptrs->fillvalue[colorindex])
                    {
                        indexoutpixel[colorindex] = (quint16)qMin(qMax(qRound(1023.0 * (float)(pixel[colorindex] - imageptrs->minRadianceIndex[colorindex] ) / (float)(imageptrs->maxRadianceIndex[colorindex] - imageptrs->minRadianceIndex[colorindex])), 0), 1023);
                        valgamma = pow( indexoutpixel[colorindex], gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        pixelout[colorindex] = (valcontrast);
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(pixel[colorindex] != imageptrs->fillvalue[colorindex])
                    {
                        indexoutpixel[colorindex] = (quint16)qMin(qMax(qRound(1023.0 * (float)(pixel[colorindex] - this->stat_min[colorindex] ) / (float)(this->stat_max[colorindex] - this->stat_min[colorindex])), 0), 1023);
                        valgamma = pow( indexoutpixel[colorindex], gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        pixelout[colorindex] = (valcontrast);
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( pixel[colorindex] != imageptrs->fillvalue[colorindex])
                    {
                        quint16 val = (quint16)qMin(qMax(qRound(4095.0 * (float)(pixel[colorindex] - this->stat_min[colorindex] ) / (float)(this->stat_max[colorindex] - this->stat_min[colorindex])), 0), 4095);
                        indexoutpixel[colorindex] = (quint16)(qMin(qMax((int)imageptrs->lut_mtg[colorindex][val], 0), 4095));
                        valgamma = pow( indexoutpixel[colorindex]/4, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        pixelout[colorindex] = (valcontrast);
                    }
                }
            }

            if(this->kindofimage == "VIS_IR")
            {
                if(pixel[0] != imageptrs->fillvalue[0])
                {
                    pixelout[0] = quint16(this->inversevector[0] ? (255 - pixelout[0]) : pixelout[0]);
                    pixelout[1] = pixelout[0];
                    pixelout[2] = pixelout[0];
                    row_col_geo[pixelx] = qRgb(pixelout[0], pixelout[1], pixelout[2]);
                }
            }
            else if(this->kindofimage == "VIS_IR Color")
            {
                if(this->spectrumvector.at(3).length() > 0)
                {
                    ret = pixconv.pixcoord2geocoord(sub_lon, pixelx,
                                                    opts.geosatellites[geoindex].imageheighthrv0 - 1 - line, coff, loff, cfac, lfac, &latitude, &longitude);

                    if(pixel[0] != imageptrs->fillvalue[0])
                    {
                        if(ret > -1)
                        {
                            observer.SetLocation(latitude, longitude, 0.0);
                            dat.Set(year, month, day, hours, minutes, 0, true);
                            QSun::Calculate_Solar_Position(dat.Julian(), &solar_vector);
                            QEci qeci(solar_vector, vel, dat);
                            qtopo = observer.GetLookAngle(qeci);
                            elev = qtopo.elevation * 180.0/PIE;


                            if(elev <= 0.0)
                            {
                                row_col_geo[pixelx] = row_col_night_scaled[pixelx];
                                //row_col[pixelx] = qRgb(255, 0, 0);
                            }
                            else
                            {
                                pixelout[0] = quint16(this->inversevector[0] ? (255 - pixelout[0]) : pixelout[0]);
                                pixelout[1] = quint16(this->inversevector[1] ? (255 - pixelout[1]) : pixelout[1]);
                                pixelout[2] = quint16(this->inversevector[2] ? (255 - pixelout[2]) : pixelout[2]);
                                row_col_geo[pixelx] = qRgb(pixelout[0], pixelout[1], pixelout[2]);
                            }

                        }
                    }
                }
                else
                {
                    if(pixel[0] != imageptrs->fillvalue[0])
                    {
                        pixelout[0] = quint16(this->inversevector[0] ? (255 - pixelout[0]) : pixelout[0]);
                        pixelout[1] = quint16(this->inversevector[1] ? (255 - pixelout[1]) : pixelout[1]);
                        pixelout[2] = quint16(this->inversevector[2] ? (255 - pixelout[2]) : pixelout[2]);
                        row_col_geo[pixelx] = qRgb(pixelout[0], pixelout[1], pixelout[2]);
                    }
                }

            }
        }

        linelocal++;
    }

}



void SegmentListGeostationary::CalculateLUTGeoMTG256(int colorindex)
{
    qDebug() << "start SegmentListGeostationary::CalculateLUTGeoMTG()";
    long histogram[256];

    for (int j = 0; j < 256; j++)
    {
        histogram[j] = 0;
    }

    quint16 pixel;
    for (int line = 0; line < imageptrs->mtg_total_number_of_rows[0]; line++)
    {
        for (int pixelx = 0; pixelx < imageptrs->mtg_total_number_of_columns[0]; pixelx++)
        {
            if(colorindex == 0)
                pixel = *(imageptrs->ptrRed[0] + line * imageptrs->mtg_total_number_of_columns[0] + pixelx);
            else if(colorindex == 1)
                pixel = *(imageptrs->ptrRed[1] + line * imageptrs->mtg_total_number_of_columns[0] + pixelx);
            else if(colorindex == 2)
                pixel = *(imageptrs->ptrRed[2] + line * imageptrs->mtg_total_number_of_columns[0] + pixelx);
            else
                pixel = imageptrs->fillvalue[colorindex];

            if(pixel != imageptrs->fillvalue[colorindex])
            {
                //quint16 indexout = (quint16)qMin(qMax(qRound(255.0 * (float)(pixel - this->stat_min[colorindex])/(float)(this->stat_max[colorindex] - this->stat_min[colorindex])), 0), 255);
                quint16 indexout = (quint16)(pixel/16);
                histogram[indexout]++;
            }
        }
    }


    // float scale = 256.0 / (NbrOfSegmentLinesSelected() * earth_views);    // scale factor ,so the values in LUT are from 0 to MAX_VALUE
    double newscale = (double)(256.0 / (double)this->active_pixels[colorindex]);

    qDebug() << QString("newscale = %1 active pixels = %2").arg(newscale).arg(this->active_pixels[colorindex]);

    unsigned long long sum_ch = 0;
    bool okmin, okmax;

    okmin = false;
    okmax = false;

    // min/maxRadianceIndex = index of 95% ( 2.5% of 256 = 102, 97.5% of 256 = 3993 )
    for( int i = 0; i < 256; i++)
    {
        sum_ch += histogram[i];
        imageptrs->lut_ch[colorindex][i] = (quint16)((double)sum_ch * newscale);
        imageptrs->lut_ch[colorindex][i] = ( imageptrs->lut_ch[colorindex][i] > 255 ? 255 : imageptrs->lut_ch[colorindex][i]);
        if(imageptrs->lut_ch[colorindex][i] > 6 && okmin == false)
        {
            okmin = true;
            imageptrs->minRadianceIndex[colorindex] = i;
        }
        if(imageptrs->lut_ch[colorindex][i] > 250 && okmax == false)
        {
            okmax = true;
            imageptrs->maxRadianceIndex[colorindex] = i;
        }
    }

    //    for( int i = 0; i < 256; i++)
    //    {
    //        qDebug() << QString("lut_ch[%1][%2] = %3").arg(colorindex).arg(i).arg(imageptrs->lut_ch[colorindex][i]);
    //    }

    qDebug() << QString("minRadianceIndex [%1] = %2 maxRadianceIndex [%3] = %4").arg(colorindex).arg(imageptrs->minRadianceIndex[colorindex]).arg(colorindex).arg(imageptrs->maxRadianceIndex[colorindex]);
}


void SegmentListGeostationary::ComposeVISIR()
{

    qDebug() << "==========start ComposeVISIR geoindex = " << geoindex << " ==================";

    int width = opts.geosatellites[geoindex].imagewidth;
    int height = opts.geosatellites[geoindex].imageheight;
    size_t nbrpix = width*height;
    int nbroflinespersegment = opts.geosatellites[geoindex].segmentlength;

    quint16 *pixelsRed = NULL;
    quint16 *pixelsGreen = NULL;
    quint16 *pixelsBlue = NULL;
    quint16 *pixelsNight = NULL;

    pixelsRed = new quint16[nbrpix];
    if(kindofimage == "VIS_IR Color")
    {
        pixelsGreen = new quint16[nbrpix];
        pixelsBlue = new quint16[nbrpix];
        if(this->spectrumvector.at(3).length() > 0)
            pixelsNight = new quint16[nbrpix];

    }

    for( int i = (bisRSS ? 5 : 0); i < opts.geosatellites[geoindex].maxsegments + (bisRSS ? 5 : 0); i++)
    {
        if(imageptrs->ptrRed[i] != NULL)
            memcpy(pixelsRed + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, imageptrs->ptrRed[i], nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
        else
            memset(pixelsRed + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, 0, nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));

    }

    if(kindofimage == "VIS_IR Color")
    {
        for( int i = (bisRSS ? 5 : 0); i < opts.geosatellites[geoindex].maxsegments + (bisRSS ? 5 : 0); i++)
        {
            if(imageptrs->ptrGreen[i] != NULL)
                memcpy(pixelsGreen + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, imageptrs->ptrGreen[i], nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
            else
                memset(pixelsGreen + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, 0, nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
        }
        for( int i = (bisRSS ? 5 : 0); i < opts.geosatellites[geoindex].maxsegments + (bisRSS ? 5 : 0); i++)
        {
            if(imageptrs->ptrBlue[i] != NULL)
                memcpy(pixelsBlue + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, imageptrs->ptrBlue[i], nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
            else
                memset(pixelsBlue + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, 0, nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
        }
        if(this->spectrumvector.at(3).length() > 0)
        {
            for( int i = (bisRSS ? 5 : 0); i < opts.geosatellites[geoindex].maxsegments + (bisRSS ? 5 : 0); i++)
            {
                if(imageptrs->ptrNight[i] != NULL)
                    memcpy(pixelsNight + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, imageptrs->ptrNight[i], nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
                else
                    memset(pixelsNight + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, 0, nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));

            }
        }
    }


    CalculateMinMax(0, width, height, pixelsRed, 0);
    CalculateLUTGeo(0, pixelsRed, 0);
    //equalizeHistogram(pixelsRed, width, height, 0, 0, 1023);
    if(kindofimage == "VIS_IR Color")
    {
        CalculateMinMax(1, width, height, pixelsGreen, 0);
        CalculateLUTGeo(1, pixelsGreen, 0);
        //equalizeHistogram(pixelsGreen, width, height, 1, 0, 1023);
        CalculateMinMax(2, width, height, pixelsBlue, 0);
        CalculateLUTGeo(2, pixelsBlue, 0);
        //equalizeHistogram(pixelsBlue, width, height, 2, 0, 1023);
        if(this->spectrumvector.at(3).length() > 0)
        {
            CalculateMinMax(3, width, height, pixelsNight, 0);
            CalculateLUTGeo(3, pixelsNight, 0);
            //equalizeHistogram(pixelsNight, width, height, 3, 0, 1023);
            imageptrs->CLAHE(pixelsNight, 3712, 3712, 0, 1023, 16, 16, 256, 5);

        }
    }

    computeGeoImageVISIR(pixelsRed, pixelsGreen, pixelsBlue, pixelsNight);

    //    QVector<int> vec;

    //    for(int i = 0; i < opts.geosatellites[geoindex].imageheight; i++)
    //    {
    //        vec.append(i);
    //    }

    //    auto callbackMethod = std::bind(this->concurrentSetRed, this, std::placeholders::_1, 50);
    //    QtConcurrent::blockingMap(vec, callbackMethod);


    if (pixelsRed != NULL)
    {
        delete [] pixelsRed;
        pixelsRed = NULL;
    }
    if (pixelsGreen != NULL)
    {
        delete [] pixelsGreen;
        pixelsGreen = NULL;
    }
    if (pixelsBlue != NULL)
    {
        delete [] pixelsBlue;
        pixelsBlue = NULL;
    }
    if (pixelsNight != NULL)
    {
        delete [] pixelsNight;
        pixelsNight = NULL;
    }


    //    delete [] pixelsRed;
    //    if(kindofimage == "VIS_IR Color")
    //    {
    //        delete [] pixelsGreen;
    //        delete [] pixelsBlue;
    //        if(this->spectrumvector.at(3).length() > 0)
    //            delete [] pixelsNight;
    //    }

}

void SegmentListGeostationary::concurrentSetRed(SegmentListGeostationary *sm, const int &line, const int &value)
{
    QRgb *row_col;
    quint16 r,g, b;

    float red = 1.0/value;
    row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(line);
    for(int pixelx = 0; pixelx < opts.geosatellites[sm->geoindex].imagewidth; pixelx++)
    {
        r = qRound(qRed(row_col[pixelx]) * red);
        g = qGreen(row_col[pixelx]);
        b = qBlue(row_col[pixelx]);
        row_col[pixelx] = qRgb(r, g , b);
    }
}

void SegmentListGeostationary::computeGeoImageVISIR(quint16 *pixelsRed, quint16 *pixelsGreen, quint16 *pixelsBlue, quint16 *pixelsNight)
{
    QRgb *row_col;
    QRgb *row_col_bitmap;
    quint16 cred, cgreen, cblue, cnight;
    quint16 r = 0, g = 0, b = 0, n = 0;
    quint16 indexoutrc, indexoutgc, indexoutbc, indexoutnc;

    double gamma = opts.meteosatgamma;
    double gammafactor = 1023 / pow(1023, gamma);
    quint16 valgamma;
    quint8 valcontrast;
    QImage *im = NULL;

    Vector3 solar_vector;
    Vector3 vel;
    QObserver observer;
    QSgp4Date dat;
    QGeodetic qgeo;
    QTopocentric qtopo;

    double elev;
    double twilight = 15.0;

    int year, month, day, hours, minutes;
    year = this->filedatestring.mid(0, 4).toInt();
    month = this->filedatestring.mid(4, 2).toInt();
    day = this->filedatestring.mid(6, 2).toInt();
    hours = this->filedatestring.mid(8, 2).toInt();
    minutes = this->filedatestring.mid(10, 2).toInt();

    pixgeoConversion pixconv;

    double sub_lon = opts.geosatellites[geoindex].longitude;

    long coff = opts.geosatellites[geoindex].coff;
    long loff = opts.geosatellites[geoindex].loff;
    double cfac = opts.geosatellites[geoindex].cfac;
    double lfac = opts.geosatellites[geoindex].lfac;

    double latitude, longitude;
    int ret;

    im = CalculateBitMap(false);

    qDebug() << "SegmentListGeostationary::computeGeoImage";
    int nbroflinespersegment = opts.geosatellites[geoindex].segmentlength;

    for (int line = opts.geosatellites[geoindex].maxsegments*nbroflinespersegment - 1; line >= 0; line--)
    {
        if(m_GeoSatellite == eGeoSatellite::GOMS3)
            row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(line);
        else
        {
            row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(opts.geosatellites[geoindex].imageheight - 1 - line);
            row_col_bitmap = (QRgb*)imageptrs->ptrimagebitmap->scanLine(opts.geosatellites[geoindex].imageheight - 1 - line);
        }


        for (int pixelx = opts.geosatellites[geoindex].imagewidth - 1; pixelx >= 0; pixelx--)
        {
            if(kindofimage == "VIS_IR Color")
            {
                cred = *(pixelsRed + line * opts.geosatellites[geoindex].imagewidth + pixelx);
                cgreen = *(pixelsGreen + line * opts.geosatellites[geoindex].imagewidth + pixelx);
                cblue = *(pixelsBlue + line * opts.geosatellites[geoindex].imagewidth + pixelx);
                if(pixelsNight != NULL)
                    cnight = *(pixelsNight + line * opts.geosatellites[geoindex].imagewidth + pixelx);

                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - imageptrs->minRadianceIndex[0] ) / (float)(imageptrs->maxRadianceIndex[0] - imageptrs->minRadianceIndex[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    else {
                        r = 0;
                    }

                    if(cgreen < 65528)
                    {
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cgreen - imageptrs->minRadianceIndex[1] ) / (float)(imageptrs->maxRadianceIndex[1] - imageptrs->minRadianceIndex[1])), 0), 1023);
                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    else {
                        g = 0;
                    }
                    if(cblue < 65528)
                    {
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cblue - imageptrs->minRadianceIndex[2] ) / (float)(imageptrs->maxRadianceIndex[2] - imageptrs->minRadianceIndex[2])), 0), 1023);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                    else {
                        b = 0;
                    }
                    if(pixelsNight != NULL)
                    {
                        if(cnight < 65528)
                        {
                            indexoutnc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cnight - imageptrs->minRadianceIndex[3] ) / (float)(imageptrs->maxRadianceIndex[3] - imageptrs->minRadianceIndex[3])), 0), 1023);
                            //indexoutnc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cnight - this->stat_min[3] ) / (float)(this->stat_max[3] - this->stat_min[3])), 0), 1023);
                            //indexoutnc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[3][indexoutnc]), 0), 1023);

                            indexoutnc = cnight;

                            valgamma = pow( indexoutnc, gamma) * gammafactor;
                            if (valgamma > 1023)
                                valgamma = 1023;

                            valcontrast = ContrastStretch(valgamma);
                            n = quint8(valcontrast);
                            if (n > 255)
                                n = 255;
                        }
                        else {
                            n = 0;
                        }
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);

                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    else {
                        r = 0;
                    }
                    if(cgreen < 65528)
                    {
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cgreen - this->stat_min[1] ) / (float)(this->stat_max[1] - this->stat_min[1])), 0), 1023);
                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    else {
                        g = 0;
                    }
                    if(cblue < 65528)
                    {
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cblue - this->stat_min[2] ) / (float)(this->stat_max[2] - this->stat_min[2])), 0), 1023);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                    else {
                        b = 0;
                    }
                    if(pixelsNight != NULL)
                    {
                        if(cnight < 65528)
                        {
                            //                            indexoutnc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cnight - this->stat_min[3] ) / (float)(this->stat_max[3] - this->stat_min[3])), 0), 1023);
                            indexoutnc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cnight - this->stat_min[3] ) / (float)(this->stat_max[3] - this->stat_min[3])), 0), 1023);
                            indexoutnc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[3][indexoutnc]), 0), 1023);

                            valgamma = pow( indexoutnc, gamma) * gammafactor;
                            if (valgamma > 1023)
                                valgamma = 1023;

                            valcontrast = ContrastStretch(valgamma);
                            n = quint8(valcontrast);
                            if (n > 255)
                                n = 255;
                        }
                        else {
                            n = 0;
                        }

                    }
                }
                else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        indexoutrc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[0][indexoutrc]), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    else {
                        r = 0;
                    }

                    if( cgreen < 65528)
                    {
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cgreen - this->stat_min[1] ) / (float)(this->stat_max[1] - this->stat_min[1])), 0), 1023);
                        indexoutgc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[1][indexoutgc]), 0), 1023);
                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    else {
                        g = 0;
                    }
                    if( cblue < 65528)
                    {
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cblue - this->stat_min[2] ) / (float)(this->stat_max[2] - this->stat_min[2])), 0), 1023);
                        indexoutbc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[2][indexoutbc]), 0), 1023);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                    else {
                        b = 0;
                    }
                    if(pixelsNight != NULL)
                    {
                        if(cnight < 65528)
                        {
                            indexoutnc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cnight - this->stat_min[3] ) / (float)(this->stat_max[3] - this->stat_min[3])), 0), 1023);
                            indexoutnc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[3][indexoutnc]), 0), 1023);
                            valgamma = pow( indexoutnc, gamma) * gammafactor;
                            if (valgamma > 1023)
                                valgamma = 1023;

                            valcontrast = ContrastStretch(valgamma);
                            n = quint8(valcontrast);
                            if (n > 255)
                                n = 255;
                        }
                        else {
                            n = 0;
                        }
                    }

                }

                if(m_GeoSatellite == eGeoSatellite::GOMS3 )
                    row_col[pixelx] = qRgb(r,g,b);
                else
                {

                    r = quint16(this->inversevector[0] ? (255 - r) : r);
                    g = quint16(this->inversevector[1] ? (255 - g) : g);
                    b = quint16(this->inversevector[2] ? (255 - b) : b);
                    if(pixelsNight != NULL)
                    {
                        if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 0)
                            n = 0;
                        else
                            n = quint16(this->inversevector[3] ? (255 - n) : n);
                    }
                }

                ret = pixconv.pixcoord2geocoord(sub_lon, opts.geosatellites[geoindex].imagewidth - 1 - pixelx,
                                                opts.geosatellites[geoindex].imageheight - 1 - line, coff, loff, cfac, lfac, &latitude, &longitude);
                if(ret == -1)
                    row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255));
                else
                {
                    observer.SetLocation(latitude, longitude, 0.0);
                    dat.Set(year, month, day, hours, minutes, 0, true);
                    QSun::Calculate_Solar_Position(dat.Julian(), &solar_vector);
                    QEci qeci(solar_vector, vel, dat);
                    qtopo = observer.GetLookAngle(qeci);
                    elev = qtopo.elevation * 180.0/PIE;

                    if(elev <= 0.0)
                    {
                        if(m_GeoSatellite == eGeoSatellite::GOMS3 )
                            row_col[pixelx] = qRgb(n, n, n);
                        else
                        {
                            if(n == 0)
                                row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255) );
                            else
                                row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(n, n, n);
                        }

                    }
                    else if(elev > 0.0 && elev < twilight)
                    {
                        int percentday = (int)(100.0 * elev / twilight);
                        int percentnight = 100 - percentday;
                        int red = (percentday*r + percentnight*n)/100;
                        red = (red > 255 ? 255 : red);

                        int green = (percentday*g + percentnight*n)/100;
                        green = (green > 255 ? 255 : green);

                        int blue = (percentday*b + percentnight*n)/100;
                        blue = (blue > 255 ? 255 : blue);
                        if(opts.geosatellites[geoindex].rss)
                        {
                            if( (opts.geosatellites[geoindex].rss ? 1392 : 3712) - 100 < opts.geosatellites[geoindex].imageheight - 1 - line)
                                row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255));
                            else
                            {
                                if(red == 0 && green == 0 && blue == 0)
                                    row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255));
                                else
                                    row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(red, green, blue);
                            }
                        }
                        else
                        {
                            if(m_GeoSatellite == eGeoSatellite::GOMS3 )
                                row_col[pixelx] = qRgb(red, green, blue);
                            else
                            {
                                if(red == 0 && green == 0 && blue == 0)
                                    row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255));
                                else
                                    row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(red, green, blue);
                            }
                        }
                    }
                    else
                    {
                        if(m_GeoSatellite == eGeoSatellite::GOMS3 )
                            row_col[pixelx] = qRgb(r, g, b);
                        else
                        {
                            if(r == 0 && g == 0 && b == 0)
                                row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255));
                            else
                                row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(r, g, b);
                        }
                    }
                }

            }
            else if(kindofimage == "VIS_IR")
            {
                cred = *(pixelsRed + line * opts.geosatellites[geoindex].imagewidth + pixelx);

                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - imageptrs->minRadianceIndex[0] ) / (float)(imageptrs->maxRadianceIndex[0] - imageptrs->minRadianceIndex[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }
                else // if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        indexoutrc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[0][indexoutrc]), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }

                g = r;
                b = r;

                if(m_GeoSatellite == eGeoSatellite::GOMS3 )
                    row_col[pixelx] = qRgb(r,g,b);
                else
                {
                    if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 0)
                    {
                        r = 0;
                        g = 0;
                        b = 0;
                    }
                    //                    else if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 255)
                    //                    {
                    //                        r = quint16(this->inversevector[0] ? (r == 255 ? 0 : r) : r);
                    //                        g = r;
                    //                        b = r;
                    //                    }
                    else
                    {
                        r = quint16(this->inversevector[0] ? (255 - r) : r);
                        g = r;
                        b = r;
                    }
                    if(r == 0 && g == 0 && b == 0)
                        row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255));
                    else
                        row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(r, g, b);
                }
            }
        }
    }

    if(im != NULL)
    {
        delete im;
        im = NULL;
    }


}

void SegmentListGeostationary::computeGeoImageHimawari(quint16 *pixelsRed, quint16 *pixelsGreen, quint16 *pixelsBlue, quint16 *pixelsNight)
{
    QRgb *row_col;
    QRgb *row_col_bitmap;
    quint16 cred, cgreen, cblue, cnight;
    quint16 r = 0, g = 0, b = 0, n = 0;
    quint16 indexoutrc, indexoutgc, indexoutbc, indexoutnc;

    double gamma = opts.meteosatgamma;
    double gammafactor = 1023 / pow(1023, gamma);
    quint16 valgamma;
    quint8 valcontrast;
    QImage *im = NULL;

    Vector3 solar_vector;
    Vector3 vel;
    QObserver observer;
    QSgp4Date dat;
    QGeodetic qgeo;
    QTopocentric qtopo;

    double elev;
    double twilight = 12.0;


    int year, month, day, hours, minutes;
    year = this->filedatestring.mid(0, 4).toInt();
    month = this->filedatestring.mid(4, 2).toInt();
    day = this->filedatestring.mid(6, 2).toInt();
    hours = this->filedatestring.mid(8, 2).toInt();
    minutes = this->filedatestring.mid(10, 2).toInt();

    pixgeoConversion pixconv;

    double sub_lon = opts.geosatellites[geoindex].longitude;

    long coff = opts.geosatellites[geoindex].coff;
    long loff = opts.geosatellites[geoindex].loff;
    double cfac = opts.geosatellites[geoindex].cfac;
    double lfac = opts.geosatellites[geoindex].lfac;

    double latitude, longitude;
    int ret;


    qDebug() << "SegmentListGeostationary::computeGeoImageHimawari";
    int nbroflinespersegment = opts.geosatellites[geoindex].segmentlength;

    im = CalculateBitMap(false);

    unsigned int i_image;

    for (int line = 0; line < opts.geosatellites[geoindex].maxsegments*nbroflinespersegment ; line++)
    {
        row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(line);
        row_col_bitmap = (QRgb*)imageptrs->ptrimagebitmap->scanLine(line);


        for (int pixelx = 0; pixelx < opts.geosatellites[geoindex].imagewidth; pixelx++)
        {
            i_image = line * opts.geosatellites[geoindex].imagewidth + pixelx;
            if(kindofimage == "VIS_IR Color")
            {
                cred = *(pixelsRed + line * opts.geosatellites[geoindex].imagewidth + pixelx);
                cgreen = *(pixelsGreen + line * opts.geosatellites[geoindex].imagewidth + pixelx);
                cblue = *(pixelsBlue + line * opts.geosatellites[geoindex].imagewidth + pixelx);
                if(pixelsNight != NULL)
                    cnight = *(pixelsNight + line * opts.geosatellites[geoindex].imagewidth + pixelx);

                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(cred < 65528)
                    {
                        if(qRed(row_col_bitmap[pixelx]) == 0)
                        {
                            indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                            indexoutrc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[0][indexoutrc]), 0), 1023);
                        }
                        else
                            indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - imageptrs->minRadianceIndex[0] ) / (float)(imageptrs->maxRadianceIndex[0] - imageptrs->minRadianceIndex[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    else {
                        r = 0;
                    }

                    if(cgreen < 65528)
                    {
                        if(qRed(row_col_bitmap[pixelx]) == 0)
                        {
                            indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cgreen - this->stat_min[1] ) / (float)(this->stat_max[1] - this->stat_min[1])), 0), 1023);
                            indexoutgc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[1][indexoutgc]), 0), 1023);
                        }
                        else
                            indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cgreen - imageptrs->minRadianceIndex[1] ) / (float)(imageptrs->maxRadianceIndex[1] - imageptrs->minRadianceIndex[1])), 0), 1023);
                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    else {
                        g = 0;
                    }
                    if(cblue < 65528)
                    {
                        if(qRed(row_col_bitmap[pixelx]) == 0)
                        {
                            indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cblue - this->stat_min[2] ) / (float)(this->stat_max[2] - this->stat_min[2])), 0), 1023);
                            indexoutbc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[2][indexoutbc]), 0), 1023);
                        }
                        else
                            indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cblue - imageptrs->minRadianceIndex[2] ) / (float)(imageptrs->maxRadianceIndex[2] - imageptrs->minRadianceIndex[2])), 0), 1023);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                    else {
                        b = 0;
                    }
                    if(pixelsNight != NULL)
                    {
                        if(cnight < 65528)
                        {
                            indexoutnc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cnight - imageptrs->minRadianceIndex[3] ) / (float)(imageptrs->maxRadianceIndex[3] - imageptrs->minRadianceIndex[3])), 0), 1023);
                            valgamma = pow( indexoutnc, gamma) * gammafactor;
                            if (valgamma > 1023)
                                valgamma = 1023;

                            valcontrast = ContrastStretch(valgamma);
                            n = quint8(valcontrast);
                            if (n > 255)
                                n = 255;
                        }
                        else {
                            n = 0;
                        }
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    else {
                        r = 0;
                    }
                    if(cgreen < 65528)
                    {
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cgreen - this->stat_min[1] ) / (float)(this->stat_max[1] - this->stat_min[1])), 0), 1023);
                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    else {
                        g = 0;
                    }
                    if(cblue < 65528)
                    {
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cblue - this->stat_min[2] ) / (float)(this->stat_max[2] - this->stat_min[2])), 0), 1023);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                    else {
                        b = 0;
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        indexoutrc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[0][indexoutrc]), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    else {
                        r = 0;
                    }

                    if( cgreen < 65528)
                    {
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cgreen - this->stat_min[1] ) / (float)(this->stat_max[1] - this->stat_min[1])), 0), 1023);
                        indexoutgc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[1][indexoutgc]), 0), 1023);
                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    else {
                        g = 0;
                    }
                    if( cblue < 65528)
                    {
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cblue - this->stat_min[2] ) / (float)(this->stat_max[2] - this->stat_min[2])), 0), 1023);
                        indexoutbc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[2][indexoutbc]), 0), 1023);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                    else {
                        b = 0;
                    }

                }

                //                                        if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 0)
                //                                        {
                //                                            r = 255;
                //                                            g = 0;
                //                                            b = 0;
                //                                        }
                //                                        else if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 255)
                //                                        {
                //                                            r = quint16(this->inversevector[0] ? (r == 255 ? 0 : r) : r);
                //                                            g = quint16(this->inversevector[1] ? (g == 255 ? 0 : g) : g);
                //                                            b = quint16(this->inversevector[2] ? (b == 255 ? 0 : b) : b);
                //                                        }
                //                                        else
                {
                    r = quint16(this->inversevector[0] ? (255 - r) : r);
                    g = quint16(this->inversevector[1] ? (255 - g) : g);
                    b = quint16(this->inversevector[2] ? (255 - b) : b);
                    if(pixelsNight != NULL)
                        n = quint16(this->inversevector[3] ? (255 - n) : n);

                }

                //                    if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 0)
                //                    {
                //                        r = 255;
                //                        g = 0;
                //                        b = 0;
                //                    }
                //                    else if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 255)
                //                    {
                //                        r = 0;
                //                        g = 255;
                //                        b = 255;
                //                    }
                //                    else if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 1)
                //                    {
                //                        r = 0;
                //                        g = 255;
                //                        b = 255;
                //                    }

                if(m_GeoSatellite != eGeoSatellite::H9)
                {
                    ret = pixconv.pixcoord2geocoord(sub_lon, opts.geosatellites[geoindex].imagewidth - 1 - pixelx, line, coff, loff, cfac, lfac, &latitude, &longitude);
                    if(ret == -1)
                        row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(0, 0, 0);
                    else
                    {
                        observer.SetLocation(latitude, longitude, 0.0);
                        dat.Set(year, month, day, hours, minutes, 0, true);
                        QSun::Calculate_Solar_Position(dat.Julian(), &solar_vector);
                        QEci qeci(solar_vector, vel, dat);
                        qtopo = observer.GetLookAngle(qeci);
                        elev = qtopo.elevation * 180.0/PIE;

                        if(elev <= 0.0)
                        {
                            row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(n, n, n);

                        }
                        else
                            row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(r, g, b);
                    }
                }
                else
                {
                    row_col[pixelx] = qRgb(r,g,b);
                }

            }
            else if(kindofimage == "VIS_IR")
            {
                cred = *(pixelsRed + line * opts.geosatellites[geoindex].imagewidth + pixelx);

                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - imageptrs->minRadianceIndex[0] ) / (float)(imageptrs->maxRadianceIndex[0] - imageptrs->minRadianceIndex[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }
                else // if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        indexoutrc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[0][indexoutrc]), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }

                g = r;
                b = r;

                if(m_GeoSatellite != eGeoSatellite::H9)
                {
                    if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 0)
                    {
                        r = 0;
                        g = 0;
                        b = 0;
                    }
                    else if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 255)
                    {
                        r = quint16(this->inversevector[0] ? (r == 255 ? 0 : r) : r);
                        g = r;
                        b = r;
                    }
                    else
                    {
                        r = quint16(this->inversevector[0] ? (255 - r) : r);
                        g = r;
                        b = r;
                    }

                    row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] =  qRgb(r,g,b);
                }
                else
                {
                    r = quint16(this->inversevector[0] ? (255 - r) : r);
                    g = r;
                    b = r;
                    row_col[pixelx] = qRgb(r,g,b);
                }

            }
        }
    }

    if(im != NULL)
    {
        delete im;
        im = NULL;
    }


}

void SegmentListGeostationary::computeGeoImageHimawari_save(quint16 *pixelsRed, quint16 *pixelsGreen, quint16 *pixelsBlue, quint16 *pixelsNight)
{
    QRgb *row_col;
    QRgb *row_col_bitmap;
    quint16 cred, cgreen, cblue, cnight;
    quint16 r = 0, g = 0, b = 0, n = 0;
    quint16 indexoutrc, indexoutgc, indexoutbc, indexoutnc;

    double gamma = opts.meteosatgamma;
    double gammafactor = 1023 / pow(1023, gamma);
    quint16 valgamma;
    quint8 valcontrast;
    QImage *im = NULL;

    Vector3 solar_vector;
    Vector3 vel;
    QObserver observer;
    QSgp4Date dat;
    QGeodetic qgeo;
    QTopocentric qtopo;

    double elev;
    double twilight = 12.0;


    int year, month, day, hours, minutes;
    year = this->filedatestring.mid(0, 4).toInt();
    month = this->filedatestring.mid(4, 2).toInt();
    day = this->filedatestring.mid(6, 2).toInt();
    hours = this->filedatestring.mid(8, 2).toInt();
    minutes = this->filedatestring.mid(10, 2).toInt();

    pixgeoConversion pixconv;

    double sub_lon = opts.geosatellites[geoindex].longitude;

    long coff = opts.geosatellites[geoindex].coff;
    long loff = opts.geosatellites[geoindex].loff;
    double cfac = opts.geosatellites[geoindex].cfac;
    double lfac = opts.geosatellites[geoindex].lfac;

    double latitude, longitude;
    int ret;


    qDebug() << "SegmentListGeostationary::computeGeoImageHimawari";
    int nbroflinespersegment = opts.geosatellites[geoindex].segmentlength;

    //if(m_GeoSatellite != eGeoSatellite::H9)
    im = CalculateBitMap(false);

    unsigned int i_image;

    for (int line = (m_GeoSatellite != eGeoSatellite::H9 ? opts.geosatellites[geoindex].maxsegments*nbroflinespersegment - 1 : 0);
         (m_GeoSatellite != eGeoSatellite::H9 ? line >= 0 : line < opts.geosatellites[geoindex].maxsegments*nbroflinespersegment);
         (m_GeoSatellite != eGeoSatellite::H9 ? line-- : line++))
    {
        if(m_GeoSatellite == eGeoSatellite::GOMS3)
            row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(line);
        else
        {
            if(m_GeoSatellite != eGeoSatellite::H9)
            {
                row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(opts.geosatellites[geoindex].imageheight - 1 - line);
                row_col_bitmap = (QRgb*)imageptrs->ptrimagebitmap->scanLine(opts.geosatellites[geoindex].imageheight - 1 - line);
            }
            else
            {
                row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(line);
                row_col_bitmap = (QRgb*)imageptrs->ptrimagebitmap->scanLine(line);
            }
        }

        for (int pixelx = (m_GeoSatellite != eGeoSatellite::H9 ? opts.geosatellites[geoindex].imagewidth - 1 : 0);
             (m_GeoSatellite != eGeoSatellite::H9 ? pixelx >= 0 : pixelx < opts.geosatellites[geoindex].imagewidth);
             (m_GeoSatellite != eGeoSatellite::H9 ?  pixelx-- : pixelx++))
        {
            i_image = line * opts.geosatellites[geoindex].imagewidth + pixelx;
            if(kindofimage == "VIS_IR Color")
            {
                cred = *(pixelsRed + line * opts.geosatellites[geoindex].imagewidth + pixelx);
                cgreen = *(pixelsGreen + line * opts.geosatellites[geoindex].imagewidth + pixelx);
                cblue = *(pixelsBlue + line * opts.geosatellites[geoindex].imagewidth + pixelx);
                if(pixelsNight != NULL)
                    cnight = *(pixelsNight + line * opts.geosatellites[geoindex].imagewidth + pixelx);

                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - imageptrs->minRadianceIndex[0] ) / (float)(imageptrs->maxRadianceIndex[0] - imageptrs->minRadianceIndex[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    else {
                        r = 0;
                    }

                    if(cgreen < 65528)
                    {
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cgreen - imageptrs->minRadianceIndex[1] ) / (float)(imageptrs->maxRadianceIndex[1] - imageptrs->minRadianceIndex[1])), 0), 1023);
                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    else {
                        g = 0;
                    }
                    if(cblue < 65528)
                    {
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cblue - imageptrs->minRadianceIndex[2] ) / (float)(imageptrs->maxRadianceIndex[2] - imageptrs->minRadianceIndex[2])), 0), 1023);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                    else {
                        b = 0;
                    }
                    if(pixelsNight != NULL)
                    {
                        if(cnight < 65528)
                        {
                            indexoutnc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cnight - imageptrs->minRadianceIndex[3] ) / (float)(imageptrs->maxRadianceIndex[3] - imageptrs->minRadianceIndex[3])), 0), 1023);
                            valgamma = pow( indexoutnc, gamma) * gammafactor;
                            if (valgamma > 1023)
                                valgamma = 1023;

                            valcontrast = ContrastStretch(valgamma);
                            n = quint8(valcontrast);
                            if (n > 255)
                                n = 255;
                        }
                        else {
                            n = 0;
                        }
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    else {
                        r = 0;
                    }
                    if(cgreen < 65528)
                    {
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cgreen - this->stat_min[1] ) / (float)(this->stat_max[1] - this->stat_min[1])), 0), 1023);
                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    else {
                        g = 0;
                    }
                    if(cblue < 65528)
                    {
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cblue - this->stat_min[2] ) / (float)(this->stat_max[2] - this->stat_min[2])), 0), 1023);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                    else {
                        b = 0;
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        indexoutrc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[0][indexoutrc]), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                    else {
                        r = 0;
                    }

                    if( cgreen < 65528)
                    {
                        indexoutgc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cgreen - this->stat_min[1] ) / (float)(this->stat_max[1] - this->stat_min[1])), 0), 1023);
                        indexoutgc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[1][indexoutgc]), 0), 1023);
                        valgamma = pow( indexoutgc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        g = quint8(valcontrast);
                        if (g > 255)
                            g = 255;
                    }
                    else {
                        g = 0;
                    }
                    if( cblue < 65528)
                    {
                        indexoutbc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cblue - this->stat_min[2] ) / (float)(this->stat_max[2] - this->stat_min[2])), 0), 1023);
                        indexoutbc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[2][indexoutbc]), 0), 1023);
                        valgamma = pow( indexoutbc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        b = quint8(valcontrast);
                        if (b > 255)
                            b = 255;
                    }
                    else {
                        b = 0;
                    }

                }

                if(m_GeoSatellite == eGeoSatellite::GOMS3 )
                    row_col[pixelx] = qRgb(r,g,b);
                else
                {
                    //                                        if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 0)
                    //                                        {
                    //                                            r = 255;
                    //                                            g = 0;
                    //                                            b = 0;
                    //                                        }
                    //                                        else if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 255)
                    //                                        {
                    //                                            r = quint16(this->inversevector[0] ? (r == 255 ? 0 : r) : r);
                    //                                            g = quint16(this->inversevector[1] ? (g == 255 ? 0 : g) : g);
                    //                                            b = quint16(this->inversevector[2] ? (b == 255 ? 0 : b) : b);
                    //                                        }
                    //                                        else
                    {
                        r = quint16(this->inversevector[0] ? (255 - r) : r);
                        g = quint16(this->inversevector[1] ? (255 - g) : g);
                        b = quint16(this->inversevector[2] ? (255 - b) : b);
                        if(pixelsNight != NULL)
                            n = quint16(this->inversevector[3] ? (255 - n) : n);

                    }

                    //                    if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 0)
                    //                    {
                    //                        r = 255;
                    //                        g = 0;
                    //                        b = 0;
                    //                    }
                    //                    else if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 255)
                    //                    {
                    //                        r = 0;
                    //                        g = 255;
                    //                        b = 255;
                    //                    }
                    //                    else if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 1)
                    //                    {
                    //                        r = 0;
                    //                        g = 255;
                    //                        b = 255;
                    //                    }
                }

                if(m_GeoSatellite != eGeoSatellite::H9)
                {
                    ret = pixconv.pixcoord2geocoord(sub_lon, opts.geosatellites[geoindex].imagewidth - 1 - pixelx, line, coff, loff, cfac, lfac, &latitude, &longitude);
                    if(ret == -1)
                        row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(0, 0, 0);
                    else
                    {
                        observer.SetLocation(latitude, longitude, 0.0);
                        dat.Set(year, month, day, hours, minutes, 0, true);
                        QSun::Calculate_Solar_Position(dat.Julian(), &solar_vector);
                        QEci qeci(solar_vector, vel, dat);
                        qtopo = observer.GetLookAngle(qeci);
                        elev = qtopo.elevation * 180.0/PIE;

                        if(elev <= 0.0)
                        {
                            row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(n, n, n);

                        }
                        else
                            row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(r, g, b);
                    }
                }
                else
                    row_col[pixelx] = qRgb(r,g,b);

            }
            else if(kindofimage == "VIS_IR")
            {
                cred = *(pixelsRed + line * opts.geosatellites[geoindex].imagewidth + pixelx);

                if(this->histogrammethod == CMB_HISTO_NONE_95)
                {
                    if(cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - imageptrs->minRadianceIndex[0] ) / (float)(imageptrs->maxRadianceIndex[0] - imageptrs->minRadianceIndex[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }
                else if(this->histogrammethod == CMB_HISTO_NONE_100)
                {
                    if(cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }
                else // if(this->histogrammethod == CMB_HISTO_EQUALIZE)
                {
                    if( cred < 65528)
                    {
                        indexoutrc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cred - this->stat_min[0] ) / (float)(this->stat_max[0] - this->stat_min[0])), 0), 1023);
                        indexoutrc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[0][indexoutrc]), 0), 1023);
                        valgamma = pow( indexoutrc, gamma) * gammafactor;
                        if (valgamma > 1023)
                            valgamma = 1023;

                        valcontrast = ContrastStretch(valgamma);
                        r = quint8(valcontrast);
                        if (r > 255)
                            r = 255;
                    }
                }

                g = r;
                b = r;

                if(m_GeoSatellite == eGeoSatellite::GOMS3 )
                    row_col[pixelx] = qRgb(r,g,b);
                else
                {
                    if(m_GeoSatellite != eGeoSatellite::H9)
                    {
                        if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 0)
                        {
                            r = 0;
                            g = 0;
                            b = 0;
                        }
                        else if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidth - 1 - pixelx]) == 255)
                        {
                            r = quint16(this->inversevector[0] ? (r == 255 ? 0 : r) : r);
                            g = r;
                            b = r;
                        }
                        else
                        {
                            r = quint16(this->inversevector[0] ? (255 - r) : r);
                            g = r;
                            b = r;
                        }

                        row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] =  qRgb(r,g,b);
                    }
                    else
                    {
                        r = quint16(this->inversevector[0] ? (255 - r) : r);
                        g = r;
                        b = r;
                        row_col[pixelx] = qRgb(r,g,b);
                    }
                }
            }
        }
    }

    if(im != NULL)
    {
        delete im;
        im = NULL;
    }


}

void SegmentListGeostationary::ComposeVISIR_Alt()
{

    QRgb *row_col;
    quint16 cred, cgreen, cblue;
    quint16 r,g, b;
    quint16 indexoutrc, indexoutgc, indexoutbc;

    qDebug() << "==========start ComposeVISIR ==================";

    int width = opts.geosatellites[geoindex].imagewidth;
    int height = opts.geosatellites[geoindex].imageheight;
    size_t nbrpix = width*height;
    int nbroflinespersegment = 464;

    //    if(m_GeoSatellite == eGeoSatellite::GOES_15)
    //        nbroflinespersegment = 580;
    //    else
    //        nbroflinespersegment = 464;

    quint16 *pixelsRed;
    quint16 *pixelsGreen;
    quint16 *pixelsBlue;

    pixelsRed = new quint16[nbrpix];
    if(kindofimage == "VIS_IR Color")
    {
        pixelsGreen = new quint16[nbrpix];
        pixelsBlue = new quint16[nbrpix];
    }

    for( int i = (bisRSS ? 5 : 0); i < opts.geosatellites[geoindex].maxsegments + (bisRSS ? 5 : 0); i++)
    {
        if(imageptrs->ptrRed[i] != NULL)
            memcpy(pixelsRed + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, imageptrs->ptrRed[i], nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
        else
            memset(pixelsRed + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, 0, nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
    }
    if(kindofimage == "VIS_IR Color")
    {
        for( int i = (bisRSS ? 5 : 0); i < opts.geosatellites[geoindex].maxsegments + (bisRSS ? 5 : 0); i++)
        {
            if(imageptrs->ptrGreen[i] != NULL)
                memcpy(pixelsGreen + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, imageptrs->ptrGreen[i], nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
            else
                memset(pixelsGreen + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, 0, nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
        }
        for( int i = (bisRSS ? 5 : 0); i < opts.geosatellites[geoindex].maxsegments + (bisRSS ? 5 : 0); i++)
        {
            if(imageptrs->ptrBlue[i] != NULL)
                memcpy(pixelsBlue + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, imageptrs->ptrBlue[i], nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
            else
                memset(pixelsBlue + (bisRSS ? i - 5 : i) * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, 0, nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
        }

    }

    int fillValue[3];
    fillValue[0] = 0;
    fillValue[1] = 0;
    fillValue[2] = 0;

    CalculateMinMax(0, width, height, pixelsRed, 0);
    normalizeMinMax(width, height,pixelsRed, this->stat_min[0], this->stat_max[0], fillValue[0], 255 );

    //    CalculateLUTGeo(0, pixelsRed, 0);
    if(kindofimage == "VIS_IR Color")
    {
        CalculateMinMax(1, width, height, pixelsGreen, 0);
        normalizeMinMax(width, height,pixelsGreen, this->stat_min[1], this->stat_max[1], fillValue[1], 255 );
        //        CalculateLUTGeo(1, pixelsGreen, 0);
        CalculateMinMax(2, width, height, pixelsBlue, 0);
        normalizeMinMax(width, height,pixelsBlue, this->stat_min[2], this->stat_max[2], fillValue[2], 255 );
        //        CalculateLUTGeo(2, pixelsBlue, 0);
    }

    imageptrs->CLAHE(pixelsRed, 3712, 3712, this->stat_min[0], this->stat_max[0], 16, 16, 255, 3.5);
    if(kindofimage == "VIS_IR Color")
    {
        imageptrs->CLAHE(pixelsGreen, 3712, 3712, this->stat_min[1], this->stat_max[1], 16, 16, 255, 3.5);
        imageptrs->CLAHE(pixelsBlue, 3712, 3712, this->stat_min[2], this->stat_max[2], 16, 16, 255, 3.5);
    }

    long count_cred = 0;
    quint16 nindexred, nindexgreen, nindexblue;

    for (int line = opts.geosatellites[geoindex].maxsegments*nbroflinespersegment - 1; line >= 0; line--)
    {
        if(m_GeoSatellite == eGeoSatellite::GOMS3)
            row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(line);
        else
            row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(opts.geosatellites[geoindex].maxsegments*nbroflinespersegment - 1 - line);

        for (int pixelx = opts.geosatellites[geoindex].imagewidth - 1 ; pixelx >= 0; pixelx--)
        {

            if(kindofimage == "VIS_IR Color")
            {
                cred = *(pixelsRed + line * opts.geosatellites[geoindex].imagewidth + pixelx);
                cgreen = *(pixelsGreen+ line * opts.geosatellites[geoindex].imagewidth + pixelx);
                cblue = *(pixelsBlue+ line * opts.geosatellites[geoindex].imagewidth + pixelx);


                //                if( (cred == 65535) || (cgreen == 65535) || (cblue == 65535))
                if( (cred == 0) || (cgreen == 0) || (cblue == 0))
                {
                    r = 0;
                    g = 0;
                    b = 0;
                }
                else
                {
                    r = quint16(this->inversevector[0] ? 255 - cred : cred);
                    g = quint16(this->inversevector[1] ? 255 - cgreen : cgreen);
                    b = quint16(this->inversevector[2] ? 255 - cblue : cblue);
                }
            }
            else if(kindofimage == "VIS_IR")
            {
                cred = *(pixelsRed + line * opts.geosatellites[geoindex].imagewidth + pixelx);


                if( cred == 0)
                {
                    r = 0;
                    g = 0;
                    b = 0;
                }
                else
                {
                    r = quint16(this->inversevector[0] ? 255 - cred : cred);
                    g = r;
                    b = r;
                }
            }
            if(m_GeoSatellite == eGeoSatellite::GOMS3 )
                row_col[pixelx] = qRgb(r,g,b);
            else
                row_col[opts.geosatellites[geoindex].imagewidth - 1 - pixelx] = qRgb(r,g,b);

        }
    }

    qDebug() << "count_cred = " << count_cred;

    delete [] pixelsRed;
    if(kindofimage == "VIS_IR Color")
    {
        delete [] pixelsGreen;
        delete [] pixelsBlue;
    }

}

void SegmentListGeostationary::ComposeVISIRHimawari()
{

    QRgb *row_col;
    quint16 cred, cgreen, cbluen, cnight;
    quint16 r, g, b, n;
    quint16 valcontrast;

    qDebug() << "==========start ComposeVISIRHimawari geoindex = " << geoindex << " ==================";

    int width = opts.geosatellites[geoindex].imagewidth;
    int height = opts.geosatellites[geoindex].imageheight;
    size_t nbrpix = width*height;
    int nbroflinespersegment = opts.geosatellites[geoindex].segmentlength;

    quint16 *pixelsRed = NULL;
    quint16 *pixelsGreen = NULL;
    quint16 *pixelsBlue = NULL;
    quint16 *pixelsNight = NULL;

    pixelsRed = new quint16[nbrpix];
    if(kindofimage == "VIS_IR Color")
    {
        pixelsGreen = new quint16[nbrpix];
        pixelsBlue = new quint16[nbrpix];
    }

    for( int i = 0; i < 10; i++)
    {
        if(imageptrs->ptrRed[i] != NULL)
            memcpy(pixelsRed + i * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, imageptrs->ptrRed[i], nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
        else
            memset(pixelsRed + i * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, 0, nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
    }


    if(kindofimage == "VIS_IR Color")
    {
        for( int i = 0; i < 10; i++)
        {
            if(imageptrs->ptrGreen[i] != NULL)
                memcpy(pixelsGreen + i * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, imageptrs->ptrGreen[i], nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
            else
                memset(pixelsGreen + i * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, 0, nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
        }
        for( int i = 0; i < 10; i++)
        {
            if(imageptrs->ptrBlue[i] != NULL)
                memcpy(pixelsBlue + i * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, imageptrs->ptrBlue[i], nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
            else
                memset(pixelsBlue + i * nbroflinespersegment * opts.geosatellites[geoindex].imagewidth, 0, nbroflinespersegment * opts.geosatellites[geoindex].imagewidth * sizeof(quint16));
        }

    }

#if 0
    CalculateMinMax(0, width, height, pixelsRed, 0);
    CalculateLUTGeo(0, pixelsRed, 0);
    if(kindofimage == "VIS_IR Color")
    {
        CalculateMinMax(1, width, height, pixelsGreen, 0);
        CalculateLUTGeo(1, pixelsGreen, 0);
        CalculateMinMax(2, width, height, pixelsBlue, 0);
        CalculateLUTGeo(2, pixelsBlue, 0);
    }
#else
    emit this->progressCounter(20);

    CalculateMinMax(0, width, height, pixelsRed, 0);
    equalizeHistogram(pixelsRed, opts.geosatellites[geoindex].imagewidth, opts.geosatellites[geoindex].imagewidth, 0, 0, 1023);
    if(kindofimage == "VIS_IR Color")
    {
        CalculateMinMax(1, width, height, pixelsGreen, 0);
        equalizeHistogram(pixelsGreen, opts.geosatellites[geoindex].imagewidth, opts.geosatellites[geoindex].imagewidth, 1, 0, 1023);
        CalculateMinMax(2, width, height, pixelsBlue, 0);
        equalizeHistogram(pixelsBlue, opts.geosatellites[geoindex].imagewidth, opts.geosatellites[geoindex].imagewidth, 2, 0, 1023);
    }
#endif

#if 1
    emit this->progressCounter(50);

    computeGeoImageHimawari(pixelsRed, pixelsGreen, pixelsBlue, pixelsNight);
#else
    for (int line = 0; line < 5500; line++)
    {
        row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(line);

        for (int pixelx = 0 ; pixelx < 5500; pixelx++)
        {
            cred = *(pixelsRed + line * 5500 + pixelx);
            valcontrast = ContrastStretch(cred);
            if(inversevector[0])
                valcontrast = 255 - valcontrast;
            r = quint8(valcontrast);
            g = quint8(valcontrast);
            b = quint8(valcontrast);

            if(kindofimage == "VIS_IR Color")
            {
                cgreen = *(pixelsGreen + line * 5500 + pixelx);
                valcontrast = ContrastStretch(cgreen);
                if(inversevector[1])
                    valcontrast = 255 - valcontrast;
                g = quint8(valcontrast);

                cblue = *(pixelsBlue + line * 5500 + pixelx);
                valcontrast = ContrastStretch(cblue);
                if(inversevector[2])
                    valcontrast = 255 - valcontrast;
                b = quint8(valcontrast);

            }

            row_col[pixelx] = qRgb(r,g,b);
        }
    }
#endif

    delete [] pixelsRed;
    if(kindofimage == "VIS_IR Color")
    {
        delete [] pixelsGreen;
        delete [] pixelsBlue;
    }
}

void SegmentListGeostationary::ComposeHRV()
{
    qDebug() << "==========start ComposeHRV geoindex = " << geoindex << " ==================";



    //    int LECA = 11136 - LowerEastColumnActual;
    //    int LSLA = 11136 - LowerSouthLineActual;
    //    int LWCA = 11136 - LowerWestColumnActual;
    //    int LNLA = 11136 - LowerNorthLineActual;

    //    int UECA = 11136 - UpperEastColumnActual;
    //    int USLA = 11136 - UpperSouthLineActual;
    //    int UWCA = 11136 - UpperWestColumnActual;
    //    int UNLA = 11136 - UpperNorthLineActual;


    int width = opts.geosatellites[geoindex].imagewidth;
    int height = opts.geosatellites[geoindex].imageheight;
    size_t npix = 3712*3712;
    size_t npixHRV = 0;

    if (this->areatype == 1)
        npixHRV = 5568*11136;
    else
        npixHRV = 5568*5*464;

    if(opts.geosatellites.at(geoindex).rss)
    {
        npixHRV = 5568*5*464;
    }

    quint16 *pixelsHRV = NULL;
    quint16 *pixelsRed = NULL;
    quint16 *pixelsGreen = NULL;
    quint16 *pixelsBlue = NULL;
    quint16 *pixelsNight = NULL;

    pixelsHRV = new quint16[npixHRV];

    if(kindofimage == "HRV Color")
    {
        pixelsRed = new quint16[npix];
        pixelsGreen = new quint16[npix];
        pixelsBlue = new quint16[npix];
        if(this->spectrumvector.at(3).length() > 0)
            pixelsNight = new quint16[npix];
    }


    for( int i = 0, k = 0; i < (opts.geosatellites.at(geoindex).rss ? 5 : (this->areatype == 1 ? 24 : 5)); i++)
    {
        k = (opts.geosatellites.at(geoindex).rss ? 19 + i : (this->areatype == 1 ? i : 19 + i));

        if(imageptrs->ptrHRV[k] != NULL)
            memcpy(pixelsHRV + i * 464 * 5568, imageptrs->ptrHRV[k], 464 * 5568 * sizeof(quint16));
        else
            memset(pixelsHRV + i * 464 * 5568, 0, 464 * 5568 * sizeof(quint16));
    }

    // long countFiller = 0;
    // for( int i = 0; i < npixHRV; i++)
    // {
    //     if(*(pixelsHRV + i) == 0)
    //         countFiller++;
    // }
    // qDebug() << "============> count zero befor clahe = " << countFiller;

    if(kindofimage == "HRV Color")
    {
        for( int i = (opts.geosatellites.at(geoindex).rss ? 5 : 0); i < 8; i++)
        {
            if(imageptrs->ptrRed[i] != NULL)
                memcpy(pixelsRed + i * 464 * 3712, imageptrs->ptrRed[i], 464 * 3712 * sizeof(quint16));
            else
                memset(pixelsRed + i * 464 * 3712, 0, 464 * 3712 * sizeof(quint16));
        }
        for( int i = (opts.geosatellites.at(geoindex).rss ? 5 : 0); i < 8; i++)
        {
            if(imageptrs->ptrGreen[i] != NULL)
                memcpy(pixelsGreen + i * 464 * 3712, imageptrs->ptrGreen[i], 464 * 3712 * sizeof(quint16));
            else
                memset(pixelsGreen + i * 464 * 3712, 0, 464 * 3712 * sizeof(quint16));
        }
        for( int i = (opts.geosatellites.at(geoindex).rss ? 5 : 0); i < 8; i++)
        {
            if(imageptrs->ptrBlue[i] != NULL)
                memcpy(pixelsBlue + i * 464 * 3712, imageptrs->ptrBlue[i], 464 * 3712 * sizeof(quint16));
            else
                memset(pixelsBlue + i * 464 * 3712, 0, 464 * 3712 * sizeof(quint16));
        }
        if(this->spectrumvector.at(3).length() > 0)
        {
            for( int i = (opts.geosatellites.at(geoindex).rss ? 5 : 0); i < 8; i++)
            {
                if(imageptrs->ptrNight[i] != NULL)
                    memcpy(pixelsNight + i * 464 * 3712, imageptrs->ptrNight[i], 464 * 3712 * sizeof(quint16));
                else
                    memset(pixelsNight + i * 464 * 3712, 0, 464 * 3712 * sizeof(quint16));
            }
        }
    }

    emit this->progressCounter(10);


    //    if(kindofimage == "HRV Color")
    //    {
    //        imageptrs->CLAHE(pixelsRed, 3712, 3712, 0, 1023, 16, 16, 256, 3);
    //        imageptrs->CLAHE(pixelsGreen, 3712, 3712, 0, 1023, 16, 16, 256, 3);
    //        imageptrs->CLAHE(pixelsBlue, 3712, 3712, 0, 1023, 16, 16, 256, 3);
    //        if(this->spectrumvector.at(3).length() > 0)
    //        {
    ////            CalculateMinMax(3, width, height, pixelsNight, 0);
    ////            CalculateLUTGeo(3, pixelsNight, 0);
    ////            equalizeHistogram(pixelsNight, width, height, 3, 0, 1023);
    //            imageptrs->CLAHE(pixelsNight, 3712, 3712, 0, 1023, 16, 16, 256, 3);
    //        }
    //    }


    //imageptrs->CLAHE(pixelsHRV, 5568, (opts.geosatellites.at(geoindex).rss ? 5 : (this->areatype == 1 ? 24 : 5)) * 464, 0, 1023, 16, 16, 256, 4);

    // countFiller = 0;
    // for( int i = 0; i < npixHRV; i++)
    // {
    //     if(*(pixelsHRV + i) == 0)
    //         countFiller++;
    // }
    // qDebug() << "============> count zero after clahe = " << countFiller;

    if(kindofimage == "HRV Color")
    {

        CalculateMinMax(0, width, height, pixelsRed, 0);
        CalculateLUTGeo(0, pixelsRed, 0);
        equalizeHistogram(pixelsRed, width, height, 0, 0, 1023);

        CalculateMinMax(1, width, height, pixelsGreen, 0);
        CalculateLUTGeo(1, pixelsGreen, 0);
        equalizeHistogram(pixelsGreen, width, height, 1, 0, 1023);

        CalculateMinMax(2, width, height, pixelsBlue, 0);
        CalculateLUTGeo(2, pixelsBlue, 0);
        equalizeHistogram(pixelsBlue, width, height, 2, 0, 1023);

        if(this->spectrumvector.at(3).length() > 0)
        {
            CalculateMinMax(3, width, height, pixelsNight, 0);
            CalculateLUTGeo(3, pixelsNight, 0);
            equalizeHistogram(pixelsNight, width, height, 3, 0, 1023);
            imageptrs->CLAHE(pixelsNight, 3712, 3712, 0, 1023, 16, 16, 256, 5);

        }

        CalculateMinMax(4, 5568, (opts.geosatellites.at(geoindex).rss || this->areatype == 0 ? 5 * 464 : 11136 ), pixelsHRV, 0);

    }

    computeGeoImageHRV(pixelsRed, pixelsGreen, pixelsBlue, pixelsNight, pixelsHRV);


    if (pixelsHRV != NULL)
    {
        delete [] pixelsHRV;
        pixelsHRV = NULL;
    }
    if (pixelsRed != NULL)
    {
        delete [] pixelsRed;
        pixelsRed = NULL;
    }
    if (pixelsGreen != NULL)
    {
        delete [] pixelsGreen;
        pixelsGreen = NULL;
    }
    if (pixelsBlue != NULL)
    {
        delete [] pixelsBlue;
        pixelsBlue = NULL;
    }
    if (pixelsNight != NULL)
    {
        delete [] pixelsNight;
        pixelsNight = NULL;
    }
}

void SegmentListGeostationary::computeGeoImageHRV(quint16 *pixelsRed, quint16 *pixelsGreen, quint16 *pixelsBlue, quint16 *pixelsNight, quint16 *pixelsHRV)
{
    QRgb *row_col;
    QRgb *row_col_bitmap;

    quint16 cred, cgreen, cblue, cnight, c, clum;
    quint16 r, g, b, n;

    double gamma = opts.meteosatgamma;
    double gammafactor = 1023 / pow(1023, gamma);
    quint16 valgamma;
    quint8 valcontrast;

    double sub_lon = opts.geosatellites[geoindex].longitude;

    long coffhrv = opts.geosatellites[geoindex].coffhrv;
    long loffhrv = opts.geosatellites[geoindex].loffhrv;
    double cfachrv = opts.geosatellites[geoindex].cfachrv;
    double lfachrv = opts.geosatellites[geoindex].lfachrv;

    double latitude, longitude;
    int ret;
    Vector3 solar_vector;
    Vector3 vel;
    QObserver observer;
    QSgp4Date dat;
    QGeodetic qgeo;
    QTopocentric qtopo;


    int year, month, day, hours, minutes;
    year = this->filedatestring.mid(0, 4).toInt();
    month = this->filedatestring.mid(4, 2).toInt();
    day = this->filedatestring.mid(6, 2).toInt();
    hours = this->filedatestring.mid(8, 2).toInt();
    minutes = this->filedatestring.mid(10, 2).toInt();

    pixgeoConversion pixconv;

    emit this->progressCounter(50);

    int row = 0;
    int col = 0;

    double elev;
    double twilight = 12.0;

    qDebug() << "SegmentListGeostationary::computeGeoImageHRV kindofimage = " << this->kindofimage;

    for (int line = (opts.geosatellites.at(geoindex).rss ? 5 : (this->areatype == 1 ? 24 : 5))*464 - 1; line >= 0; line--)
    {
        row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine((opts.geosatellites.at(geoindex).rss ? 5 : (this->areatype == 1 ? 24 : 5))*464 - 1 - line);

        for (int pixelx = 5568 - 1 ; pixelx >= 0; pixelx--)
        {
            c = *(pixelsHRV + line * 5568 + pixelx);
            //c = 255;

            if(this->kindofimage == "HRV Color")
            {
                if(opts.geosatellites.at(geoindex).rss)
                {
                    int diff = (19*464 + line)/3 * 3712 + LowerEastColumnActual/3 + pixelx/3;
                    cred = *(pixelsRed + diff);
                    cgreen = *(pixelsGreen + diff);
                    cblue = *(pixelsBlue + diff);
                    if(this->spectrumvector.at(3).length() > 0)
                        cnight = *(pixelsNight + diff);
                    clum = (cred+cgreen+cblue)/3;
                    if( clum == 0)
                        clum = 1;

                }
                else
                {
                    if(this->areatype == 0)
                    {
                        int diff = (19*464 + line)/3 * 3712 + UpperEastColumnActual/3 + pixelx/3;
                        cred = *(pixelsRed + diff);
                        cgreen = *(pixelsGreen + diff);
                        cblue = *(pixelsBlue + diff);
                        if(this->spectrumvector.at(3).length() > 0)
                            cnight = *(pixelsNight + diff);
                        clum = (cred+cgreen+cblue)/3;
                        if( clum == 0)
                            clum = 1;
                    }
                    else
                    {
                        if(line > UpperSouthLineActual)
                        {
                            int diff = line/3 * 3712 + UpperEastColumnActual/3 + pixelx/3;
                            cred = *(pixelsRed + diff);
                            cgreen = *(pixelsGreen + diff);
                            cblue = *(pixelsBlue + diff);
                            if(this->spectrumvector.at(3).length() > 0)
                                cnight = *(pixelsNight + diff);
                            clum = (cred+cgreen+cblue)/3;
                            if( clum == 0)
                                clum = 1;
                        }
                        else
                        {
                            int diff = line/3 * 3712 + LowerEastColumnActual/3 + pixelx/3;
                            cred = *(pixelsRed + diff);
                            cgreen = *(pixelsGreen + diff);
                            cblue = *(pixelsBlue + diff);
                            if(this->spectrumvector.at(3).length() > 0)
                                cnight = *(pixelsNight + diff);
                            clum = (cred+cgreen+cblue)/3;
                            if( clum == 0)
                                clum = 1;
                        }
                    }
                }

                if( c > 0)
                {
                    c = c*2;
                    valgamma = pow( c*0.7*cred/clum, gamma) * gammafactor;
                    if (valgamma >= 1024)
                        valgamma = 1023;

                    valcontrast = ContrastStretch(valgamma);
                    r = quint8(valcontrast);
                    if (r > 255)
                        r = 255;

                    valgamma = pow( c*cgreen/clum, gamma) * gammafactor;
                    if (valgamma >= 1024)
                        valgamma = 1023;

                    valcontrast = ContrastStretch(valgamma);
                    g = quint8(valcontrast);
                    if (g > 255)
                        g = 255;

                    valgamma = pow( c*cblue/clum, gamma) * gammafactor;
                    if (valgamma >= 1024)
                        valgamma = 1023;

                    valcontrast = ContrastStretch(valgamma);
                    b = quint8(valcontrast);
                    if (b > 255)
                        b = 255;
                }
                else
                {
                    r = 0;
                    g = 0;
                    b = 0;
                }

                if(this->spectrumvector.at(3).length() > 0)
                {
                    quint16 indexoutnc;
                    //                    indexoutnc = (quint16)qMin(qMax(qRound(1023.0 * (float)(cnight - this->stat_min[3] ) / (float)(this->stat_max[3] - this->stat_min[3])), 0), 1023);
                    //                    indexoutnc = (quint16)qMin(qMax(qRound((float)imageptrs->lut_ch[3][indexoutnc]), 0), 1023);

                    indexoutnc = cnight;

                    valgamma = pow( indexoutnc, gamma) * gammafactor;
                    if (valgamma >= 1024)
                        valgamma = 1023;

                    valcontrast = ContrastStretch(valgamma);
                    n = quint8(valcontrast);
                    if (n > 255)
                        n = 255;
                    (this->inversevector.at(3) ? n = 255 - n : n);
                }

                //imageheight=1392
                //imageheighthrv0=2320
                //imageheighthrv1=11136
                //imagewidth=3712
                //imagewidthhrv0=5568
                //imagewidthhrv1=5568

                if(this->spectrumvector.at(3).length() > 0)
                {
                    if(this->areatype == 0)
                    {
                        row = opts.geosatellites[geoindex].imageheighthrv0 - 1 - line;
                        col = opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx;
                        if (row > 11136 - LowerNorthLineActual ) //LOWER
                        {
                            col = col + (11136 - 1 - LowerWestColumnActual);
                        }
                        else //UPPER
                        {
                            col = col + (11136 - 1 - UpperWestColumnActual);
                        }

                        ret = pixconv.pixcoord2geocoord(sub_lon, col, row, coffhrv, loffhrv, cfachrv, lfachrv, &latitude, &longitude);
                    }
                    else
                    {
                        row = opts.geosatellites[geoindex].imageheighthrv1 - 1 - line;
                        col = opts.geosatellites[geoindex].imagewidthhrv1 - 1 - pixelx;
                        if (row > 11136 - LowerNorthLineActual ) //LOWER
                        {
                            col = col + (11136 - 1 - LowerWestColumnActual);
                        }
                        else //UPPER
                        {
                            col = col + (11136 - 1 - UpperWestColumnActual);
                        }

                        ret = pixconv.pixcoord2geocoord(sub_lon, col, row, coffhrv, loffhrv, cfachrv, lfachrv, &latitude, &longitude);
                    }

                    if(ret == -1)
                        row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255));
                    else
                    {
                        observer.SetLocation(latitude, longitude, 0.0);
                        dat.Set(year, month, day, hours, minutes, 0, true);
                        QSun::Calculate_Solar_Position(dat.Julian(), &solar_vector);
                        QEci qeci(solar_vector, vel, dat);
                        qtopo = observer.GetLookAngle(qeci);
                        elev = qtopo.elevation * 180.0/PIE;

                        if(elev <= - 6.0)
                        {
                            row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(n, n, n);
                        }
                        else if(elev > - 6.0 && elev < 6.0)
                        {
                            double abs_elev = elev + 6.0;
                            int percentday = (int)(100.0 * abs_elev / twilight);
                            int percentnight = 100 - percentday;
                            int red = (percentday*r + percentnight*n)/100;
                            red = (red > 255 ? 255 : red);

                            int green = (percentday*g + percentnight*n)/100;
                            green = (green > 255 ? 255 : green);

                            int blue = (percentday*b + percentnight*n)/100;
                            blue = (blue > 255 ? 255 : blue);

                            int diff = (19*464 + line)/3 * 3712 + UpperEastColumnActual/3 + pixelx/3;

                            //                            if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx]) == 0)
                            //                            {
                            //                                red = 0;
                            //                                green = 0;
                            //                                blue = 0;
                            //                            }

                            if(opts.geosatellites[geoindex].rss)
                            {
                                if( (opts.geosatellites[geoindex].rss ? 1392 : 3712) - 100 < opts.geosatellites[geoindex].imageheighthrv0 - 1 - line)
                                    row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255));
                                else
                                {
                                    if(red == 0 && green == 0 && blue == 0)
                                        row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255));
                                    else
                                        row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(red, green, blue);
                                }
                            }
                            else
                            {
                                if(red == 0 && green == 0 && blue == 0)
                                    row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255));
                                else
                                    row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(red, green, blue);
                            }
                        }
                        else
                            row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(r, g, b);

                    }
                }
                else
                {
                    if( r == 0 && g == 0 && b == 0)
                        row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgba(0, 0, 0, (imageptrs->alphazero == true ? 0 : 255));
                    else
                        row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(r, g, b);
                }

            }
            else if(kindofimage == "HRV")
            {
                valgamma = pow( c, gamma) * gammafactor;
                if (valgamma >= 1024)
                    valgamma = 1023;

                valcontrast = ContrastStretch(valgamma);
                r = quint8(valcontrast);
                if (r > 255)
                    r = 255;

                row_col[5568 - 1 - pixelx] = qRgb(r,r,r);

            }
        }
    }

    emit this->progressCounter(100);


}

void SegmentListGeostationary::ComposeHRV_Alt()
{
    QRgb *row_col;
    QRgb *row_col_bitmap;

    quint16 cred, cgreen, cblue, cnight, c, clum;
    quint16 r, g, b, n;

    double gamma = opts.meteosatgamma;
    double gammafactor = 1023 / pow(1023, gamma);
    quint16 valgamma;
    quint8 valcontrast;

    Vector3 solar_vector;
    Vector3 vel;
    QObserver observer;
    QSgp4Date dat;
    QGeodetic qgeo;
    QTopocentric qtopo;


    int year, month, day, hours, minutes;
    year = this->filedatestring.mid(0, 4).toInt();
    month = this->filedatestring.mid(4, 2).toInt();
    day = this->filedatestring.mid(6, 2).toInt();
    hours = this->filedatestring.mid(8, 2).toInt();
    minutes = this->filedatestring.mid(10, 2).toInt();

    pixgeoConversion pixconv;

    double sub_lon = opts.geosatellites[geoindex].longitude;

    long coffhrv = opts.geosatellites[geoindex].coffhrv;
    long loffhrv = opts.geosatellites[geoindex].loffhrv;
    double cfachrv = opts.geosatellites[geoindex].cfachrv;
    double lfachrv = opts.geosatellites[geoindex].lfachrv;

    double latitude, longitude;
    int ret;

    //    imageptrs->ptrimagebitmap = new QImage(11136, 11136, QImage::Format_ARGB32);
    //    QPainter painter(imageptrs->ptrimagebitmap);
    //    QPoint center;
    //    center.setX(opts.geosatellites.at(geoindex).coffhrv);
    //    center.setY(opts.geosatellites.at(geoindex).loffhrv);
    //    painter.setPen(Qt::NoPen);
    //    painter.setBrush(QColor(100, 100, 100));
    //    painter.drawEllipse(center, 5500 - 3, 5500);



    //    int LECA = 11136 - LowerEastColumnActual;
    //    int LSLA = 11136 - LowerSouthLineActual;
    //    int LWCA = 11136 - LowerWestColumnActual;
    //    int LNLA = 11136 - LowerNorthLineActual;

    //    int UECA = 11136 - UpperEastColumnActual;
    //    int USLA = 11136 - UpperSouthLineActual;
    //    int UWCA = 11136 - UpperWestColumnActual;
    //    int UNLA = 11136 - UpperNorthLineActual;

    size_t npix = 3712*3712;
    size_t npixHRV = 0;

    if (this->areatype == 1)
        npixHRV = 5568*11136;
    else
        npixHRV = 5568*5*464;

    if(opts.geosatellites.at(geoindex).rss)
    {
        npixHRV = 5568*5*464;
    }

    quint16 *pixelsHRV = NULL;
    quint16 *pixelsRed = NULL;
    quint16 *pixelsGreen = NULL;
    quint16 *pixelsBlue = NULL;
    quint16 *pixelsNight = NULL;

    pixelsHRV = new quint16[npixHRV];

    if(kindofimage == "HRV Color")
    {
        pixelsRed = new quint16[npix];
        pixelsGreen = new quint16[npix];
        pixelsBlue = new quint16[npix];
        if(this->spectrumvector.at(3).length() > 0)
            pixelsNight = new quint16[npix];
    }


    for( int i = 0, k = 0; i < (opts.geosatellites.at(geoindex).rss ? 5 : (this->areatype == 1 ? 24 : 5)); i++)
    {
        k = (opts.geosatellites.at(geoindex).rss ? 19 + i : (this->areatype == 1 ? i : 19 + i));

        if(imageptrs->ptrHRV[k] != NULL)
            memcpy(pixelsHRV + i * 464 * 5568, imageptrs->ptrHRV[k], 464 * 5568 * sizeof(quint16));
        else
            memset(pixelsHRV + i * 464 * 5568, 0, 464 * 5568 * sizeof(quint16));
    }

    if(kindofimage == "HRV Color")
    {
        for( int i = (opts.geosatellites.at(geoindex).rss ? 5 : 0); i < 8; i++)
        {
            if(imageptrs->ptrRed[i] != NULL)
                memcpy(pixelsRed + i * 464 * 3712, imageptrs->ptrRed[i], 464 * 3712 * sizeof(quint16));
            else
                memset(pixelsRed + i * 464 * 3712, 0, 464 * 3712 * sizeof(quint16));
        }
        for( int i = (opts.geosatellites.at(geoindex).rss ? 5 : 0); i < 8; i++)
        {
            if(imageptrs->ptrGreen[i] != NULL)
                memcpy(pixelsGreen + i * 464 * 3712, imageptrs->ptrGreen[i], 464 * 3712 * sizeof(quint16));
            else
                memset(pixelsGreen + i * 464 * 3712, 0, 464 * 3712 * sizeof(quint16));
        }
        for( int i = (opts.geosatellites.at(geoindex).rss ? 5 : 0); i < 8; i++)
        {
            if(imageptrs->ptrBlue[i] != NULL)
                memcpy(pixelsBlue + i * 464 * 3712, imageptrs->ptrBlue[i], 464 * 3712 * sizeof(quint16));
            else
                memset(pixelsBlue + i * 464 * 3712, 0, 464 * 3712 * sizeof(quint16));
        }
        if(this->spectrumvector.at(3).length() > 0)
        {
            for( int i = (opts.geosatellites.at(geoindex).rss ? 5 : 0); i < 8; i++)
            {
                if(imageptrs->ptrNight[i] != NULL)
                    memcpy(pixelsNight + i * 464 * 3712, imageptrs->ptrNight[i], 464 * 3712 * sizeof(quint16));
                else
                    memset(pixelsNight + i * 464 * 3712, 0, 464 * 3712 * sizeof(quint16));
            }
        }
    }

    emit this->progressCounter(10);


    if(kindofimage == "HRV Color")
    {
        imageptrs->CLAHE(pixelsRed, 3712, 3712, 0, 1023, 16, 16, 256, 3);
        imageptrs->CLAHE(pixelsGreen, 3712, 3712, 0, 1023, 16, 16, 256, 3);
        imageptrs->CLAHE(pixelsBlue, 3712, 3712, 0, 1023, 16, 16, 256, 3);
        if(this->spectrumvector.at(3).length() > 0)
            imageptrs->CLAHE(pixelsNight, 3712, 3712, 0, 1023, 16, 16, 256, 5);
    }

    emit this->progressCounter(20);

    if(opts.geosatellites.at(geoindex).rss)
        imageptrs->CLAHE(pixelsHRV, 5568, 5*464, 0, 1023, 16, 16, 256, 4);
    else
    {
        if(this->areatype == 1)
            imageptrs->CLAHE(pixelsHRV, 5568, 11136, 0, 1023, 16, 16, 256, 3);
        else
            imageptrs->CLAHE(pixelsHRV, 5568, 5*464, 0, 1023, 16, 16, 256, 3);
    }

    emit this->progressCounter(50);

    int row = 0;
    int col = 0;

    double elev;
    double twilight = 12.0;

    for (int line = (opts.geosatellites.at(geoindex).rss ? 5 : (this->areatype == 1 ? 24 : 5))*464 - 1; line >= 0; line--)
    {
        row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine((opts.geosatellites.at(geoindex).rss ? 5 : (this->areatype == 1 ? 24 : 5))*464 - 1 - line);
        //        row_col_bitmap = (QRgb*)imageptrs->ptrimagebitmap->scanLine((opts.geosatellites.at(geoindex).rss ? 5 : (this->areatype == 1 ? 24 : 5))*464 - 1 - line);

        for (int pixelx = 5568 - 1 ; pixelx >= 0; pixelx--)
        {
            c = *(pixelsHRV + line * 5568 + pixelx);
            //c = 255;

            if(kindofimage == "HRV Color")
            {
                if(opts.geosatellites.at(geoindex).rss)
                {
                    int diff = (19*464 + line)/3 * 3712 + LowerEastColumnActual/3 + pixelx/3;
                    cred = *(pixelsRed + diff);
                    cgreen = *(pixelsGreen + diff);
                    cblue = *(pixelsBlue + diff);
                    if(this->spectrumvector.at(3).length() > 0)
                        cnight = *(pixelsNight + diff);
                    clum = (cred+cgreen+cblue)/3;
                    if( clum == 0)
                        clum = 1;

                }
                else
                {
                    if(this->areatype == 0)
                    {
                        int diff = (19*464 + line)/3 * 3712 + UpperEastColumnActual/3 + pixelx/3;
                        int diff1 = (((19*464 + line) * 3712 + UpperEastColumnActual + pixelx)/3);
                        cred = *(pixelsRed + diff);
                        cgreen = *(pixelsGreen + diff);
                        cblue = *(pixelsBlue + diff);
                        if(this->spectrumvector.at(3).length() > 0)
                            cnight = *(pixelsNight + diff);
                        clum = (cred+cgreen+cblue)/3;
                        if( clum == 0)
                            clum = 1;
                    }
                    else
                    {
                        if(line > UpperSouthLineActual)
                        {
                            int diff = line/3 * 3712 + UpperEastColumnActual/3 + pixelx/3;
                            cred = *(pixelsRed + diff);
                            cgreen = *(pixelsGreen + diff);
                            cblue = *(pixelsBlue + diff);
                            if(this->spectrumvector.at(3).length() > 0)
                                cnight = *(pixelsNight + diff);
                            clum = (cred+cgreen+cblue)/3;
                            if( clum == 0)
                                clum = 1;
                        }
                        else
                        {
                            int diff = line/3 * 3712 + LowerEastColumnActual/3 + pixelx/3;
                            cred = *(pixelsRed + diff);
                            cgreen = *(pixelsGreen + diff);
                            cblue = *(pixelsBlue + diff);
                            if(this->spectrumvector.at(3).length() > 0)
                                cnight = *(pixelsNight + diff);
                            clum = (cred+cgreen+cblue)/3;
                            if( clum == 0)
                                clum = 1;
                        }
                    }
                }

                valgamma = pow( c*cred/clum, gamma) * gammafactor;
                if (valgamma >= 1024)
                    valgamma = 1023;

                valcontrast = ContrastStretch(valgamma);
                r = quint8(valcontrast);
                if (r > 255)
                    r = 255;

                valgamma = pow( c*cgreen/clum, gamma) * gammafactor;
                if (valgamma >= 1024)
                    valgamma = 1023;

                valcontrast = ContrastStretch(valgamma);
                g = quint8(valcontrast);
                if (g > 255)
                    g = 255;

                valgamma = pow( c*cblue/clum, gamma) * gammafactor;
                if (valgamma >= 1024)
                    valgamma = 1023;

                valcontrast = ContrastStretch(valgamma);
                b = quint8(valcontrast);
                if (b > 255)
                    b = 255;

                if(this->spectrumvector.at(3).length() > 0)
                {
                    valgamma = pow( cnight, gamma) * gammafactor;
                    if (valgamma >= 1024)
                        valgamma = 1023;

                    valcontrast = ContrastStretch(valgamma);
                    n = quint8(valcontrast);
                    if (n > 255)
                        n = 255;
                    (this->inversevector.at(3) ? n = 255 - n : n);
                }

                //imageheight=1392
                //imageheighthrv0=2320
                //imageheighthrv1=11136
                //imagewidth=3712
                //imagewidthhrv0=5568
                //imagewidthhrv1=5568

                if(this->spectrumvector.at(3).length() > 0)
                {
                    if(this->areatype == 0)
                    {
                        row = opts.geosatellites[geoindex].imageheighthrv0 - 1 - line;
                        col = opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx;
                        if (row > 11136 - LowerNorthLineActual ) //LOWER
                        {
                            col = col + (11136 - 1 - LowerWestColumnActual);
                        }
                        else //UPPER
                        {
                            col = col + (11136 - 1 - UpperWestColumnActual);
                        }

                        ret = pixconv.pixcoord2geocoord(sub_lon, col, row, coffhrv, loffhrv, cfachrv, lfachrv, &latitude, &longitude);
                    }
                    else
                    {
                        row = opts.geosatellites[geoindex].imageheighthrv1 - 1 - line;
                        col = opts.geosatellites[geoindex].imagewidthhrv1 - 1 - pixelx;
                        if (row > 11136 - LowerNorthLineActual ) //LOWER
                        {
                            col = col + (11136 - 1 - LowerWestColumnActual);
                        }
                        else //UPPER
                        {
                            col = col + (11136 - 1 - UpperWestColumnActual);
                        }

                        ret = pixconv.pixcoord2geocoord(sub_lon, col, row, coffhrv, loffhrv, cfachrv, lfachrv, &latitude, &longitude);
                    }

                    if(ret == -1)
                        row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(255, 0, 0);
                    else
                    {
                        observer.SetLocation(latitude, longitude, 0.0);
                        dat.Set(year, month, day, hours, minutes, 0, true);
                        QSun::Calculate_Solar_Position(dat.Julian(), &solar_vector);
                        QEci qeci(solar_vector, vel, dat);
                        qtopo = observer.GetLookAngle(qeci);
                        elev = qtopo.elevation * 180.0/PIE;

                        if(elev <= - 6.0)
                        {
                            row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(n, n, n);
                        }
                        else if(elev > - 6.0 && elev < 6.0)
                        {
                            double abs_elev = elev + 6.0;
                            int percentday = (int)(100.0 * abs_elev / twilight);
                            int percentnight = 100 - percentday;
                            int red = (percentday*r + percentnight*n)/100;
                            red = (red > 255 ? 255 : red);

                            int green = (percentday*g + percentnight*n)/100;
                            green = (green > 255 ? 255 : green);

                            int blue = (percentday*b + percentnight*n)/100;
                            blue = (blue > 255 ? 255 : blue);

                            //                            if(qRed(row_col_bitmap[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx]) == 0)
                            //                            {
                            //                                red = 0;
                            //                                green = 0;
                            //                                blue = 0;
                            //                            }

                            if(opts.geosatellites[geoindex].rss)
                            {
                                if( (opts.geosatellites[geoindex].rss ? 1392 : 3712) - 100 < opts.geosatellites[geoindex].imageheighthrv0 - 1 - line)
                                    row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(0, 0, 0);
                                else
                                    row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(red, green, blue);
                            }
                            else
                            {
                                row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(red, green, blue);
                            }
                        }

                        else
                            row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(r, g, b);

                    }
                }
                else
                    row_col[opts.geosatellites[geoindex].imagewidthhrv0 - 1 - pixelx] = qRgb(r, g, b);

            }
            else if(kindofimage == "HRV")
            {
                valgamma = pow( c, gamma) * gammafactor;
                if (valgamma >= 1024)
                    valgamma = 1023;

                valcontrast = ContrastStretch(valgamma);
                r = quint8(valcontrast);
                if (r > 255)
                    r = 255;

                row_col[5568 - 1 - pixelx] = qRgb(r,r,r);

            }
        }
    }

    emit this->progressCounter(100);

    //    if(imageptrs->ptrimagebitmap != NULL)
    //    {
    //        delete imageptrs->ptrimagebitmap;
    //        imageptrs->ptrimagebitmap = NULL;
    //    }


    if (pixelsHRV != NULL)
    {
        delete [] pixelsHRV;
        pixelsHRV = NULL;
    }
    if (pixelsRed != NULL)
    {
        delete [] pixelsRed;
        pixelsRed = NULL;
    }
    if (pixelsGreen != NULL)
    {
        delete [] pixelsGreen;
        pixelsGreen = NULL;
    }
    if (pixelsBlue != NULL)
    {
        delete [] pixelsBlue;
        pixelsBlue = NULL;
    }
    if (pixelsNight != NULL)
    {
        delete [] pixelsNight;
        pixelsNight = NULL;
    }
}


void SegmentListGeostationary::CalculateMinMaxMTG(int colorindex, int index)
{
    //qDebug() << QString("CalculateMinMaxMTG colorindex = %1 index-1 = %2").arg(colorindex).arg(index-1);

    imageptrs->mtg_active_pixels[colorindex][index-1] = 0;

    imageptrs->mtg_stat_min[colorindex][index-1] = imageptrs->fillvalue[colorindex];
    imageptrs->mtg_stat_max[colorindex][index-1] = 0;

    quint16 *ptr = imageptrs->ptrMTG[colorindex][index-1];
    for (int j = 0; j < imageptrs->mtg_nbr_of_rows[colorindex][index-1]; j++) {
        for (int i = 0; i < imageptrs->mtg_nbr_of_columns[colorindex][index-1]; i++)
        {
            quint16 val = ptr[j * imageptrs->mtg_nbr_of_columns[colorindex][index-1] + i];
            if(val != imageptrs->fillvalue[colorindex])
            {
                if(val >= imageptrs->mtg_stat_max[colorindex][index-1])
                    imageptrs->mtg_stat_max[colorindex][index-1] = val;
                if(val < imageptrs->mtg_stat_min[colorindex][index-1])
                    imageptrs->mtg_stat_min[colorindex][index-1] = val;

                imageptrs->mtg_active_pixels[colorindex][index-1]++;
            }
        }
    }

    //qDebug() << QString("imageptrs->mtg_active_pixels[%1][%2] = %3").arg(colorindex).arg(index).arg(imageptrs->mtg_active_pixels[colorindex][index]);

}

void SegmentListGeostationary::CalculateMinMax(int width, int height, quint16 *ptr, quint16 &stat_min, quint16 &stat_max)
{
    stat_min = 65535;
    stat_max = 0;

    long count_zero = 0;

    for (int j = 0; j < height; j++) {
        for (int i = 0; i < width; i++)
        {
            quint16 val = ptr[j * height + i];
            if(val > 0 && val < 65528)
            {
                if(val >= stat_max)
                    stat_max = val;
                if(val < stat_min)
                    stat_min = val;
            }
            else
                count_zero++;
        }
    }
}

void SegmentListGeostationary::CalculateMinMax(int colorindex, int width, int height, quint16 *ptr, quint16 fillvalue)
{
    long cnt = 0;
    this->stat_min[colorindex] = 65535;
    this->stat_max[colorindex] = 0;

    this->active_pixels[colorindex] = 0;

    qDebug() << QString("start CalculateMinMax colorindex = %1").arg(colorindex);

    for (int j = 0; j < height; j++)
    {
        for (int i = 0; i < width; i++)
        {
            quint16 val = ptr[j * width + i];

            //                        if(colorindex == 0 && j == 1000 && i < 300)
            //                            qDebug() << val;

            if(val != fillvalue)
            {
                if(val >= this->stat_max[colorindex])
                    this->stat_max[colorindex] = val;
                if(val < this->stat_min[colorindex])
                    this->stat_min[colorindex] = val;

                this->active_pixels[colorindex]++;
            }
            else
                cnt++;
        }
    }

    qDebug() << QString("CalculateMinMax color = %1 stat_min = %2 stat_max = %3 active pixels = %4 pixels with fillvalue = %5")
                .arg(colorindex).arg(stat_min[colorindex]).arg(stat_max[colorindex]).arg(this->active_pixels[colorindex]).arg(cnt);

}

void SegmentListGeostationary::normalizeMinMax(int width, int height, quint16 *ptr, quint16 &stat_min, quint16 &stat_max, int &fillvalue, int maxvalue)
{

    quint16 pixval, pixvalnorm;

    for (int j = 0; j < height; j++) {
        for (int i = 0; i < width; i++)
        {
            pixval = ptr[j * height + i];
            if(pixval != fillvalue)
            {
                pixvalnorm = (quint16)qMin(qMax(qRound((float)maxvalue * (float)(pixval - stat_min ) / (float)(stat_max - stat_min)), 0), maxvalue);
                ptr[j * height + i] = pixvalnorm;
            }
        }
    }

    stat_min = 0;
    stat_max = maxvalue;

}

//void SegmentListGeostationary::CalculateMinMaxHimawari(int width, int height, quint16 *ptr, quint16 &stat_min, quint16 &stat_max)
//{
//    stat_min = 65535;
//    stat_max = 0;


//    for (int j = 0; j < height; j++) {
//        for (int i = 0; i < width; i++)
//        {
//            quint16 val = ptr[j * height + i];
//            if(val >= stat_max)
//                stat_max = val;
//            if(val < stat_min)
//                stat_min = val;
//        }
//    }

//}

//void SegmentListGeostationary::SetupContrastStretch(quint16 x1, quint16 y1, quint16 x2, quint16 y2, quint16 x3, quint16 y3, quint16 x4, quint16 y4)
//{
//    //Q_ASSERT(val < 1023 && x1 < 1023 && x2 < 1023 && x3 < 1023 && x4 < 1023 && y1 < 255 && y2 < 255 && y3 < 255 && y4 < 255 && x1 < x2 < x3 < x4 && y1 < y2 < y3 < y4);

//    this->d_x1 = (double)x1;
//    this->d_x2 = (double)x2;
//    this->d_x3 = (double)x3;
//    this->d_x4 = (double)x4;
//    this->d_y1 = (double)y1;
//    this->d_y2 = (double)y2;
//    this->d_y3 = (double)y3;
//    this->d_y4 = (double)y4;

//    A1 = (d_y2 - d_y1)/(d_x2 - d_x1);
//    B1 = (d_y2 - (A1*d_x2));
//    A2 = (d_y3 - d_y2)/(d_x3 - d_x2);
//    B2 = (d_y3 - (A2*d_x3));
//    A3 = (d_y4 - d_y3)/(d_x4 - d_x3);
//    B3 = (d_y4 - (A3*d_x4));
//    //qDebug() << QString("A1 = %1;B1 = %2;A2 = %3;B2 = %4;A3 = %5;B3 = %6").arg(A1).arg(B1).arg(A2).arg(B2).arg(A3).arg(B3);
//}

//quint16 SegmentListGeostationary::ContrastStretch(quint16 val)
//{
//    double res;
//    if (val >= d_x1 && val < d_x2 )
//    {
//        res = double(val)*A1 + B1;
//    }
//    else if(val >= d_x2 && val < d_x3 )
//    {
//        res = double(val)*A2 + B2;
//    }
//    else if(val >= d_x3 && val <= d_x4 )
//    {
//        res = double(val)*A3 + B3;
//    }
//    return (res > 255.0 ? 255 : quint16(res));
//}

quint16 SegmentListGeostationary::ContrastStretch(quint16 val)
{
    double res;
    res = double(val)*A1 + B1;
    return (res > 255.0 ? 255 : (res < 0 ? 0 : quint16(res)));
}

void SegmentListGeostationary::SetupContrastStretch(quint16 x1, quint16 y1, quint16 x2, quint16 y2)
{
    //Q_ASSERT(val < 1023 && x1 < 1023 && x2 < 1023 && x3 < 1023 && x4 < 1023 && y1 < 255 && y2 < 255 && y3 < 255 && y4 < 255 && x1 < x2 < x3 < x4 && y1 < y2 < y3 < y4);

    this->d_x1 = (double)x1;
    this->d_x2 = (double)x2;
    this->d_y1 = (double)y1;
    this->d_y2 = (double)y2;

    A1 = (d_y2 - d_y1)/(d_x2 - d_x1);
    B1 = (d_y2 - (A1*d_x2));
    //qDebug() << QString("A1 = %1;B1 = %2;A2 = %3;B2 = %4;A3 = %5;B3 = %6").arg(A1).arg(B1).arg(A2).arg(B2).arg(A3).arg(B3);
}

/**
 * One coordinate of the MSG satellite position, km, from its orbit polynomial.
 *
 * These are Chebyshev series over the polynomial's own validity window, mapped
 * to t in [-1, 1]:  f(t) = c0/2 + sum over k >= 1 of c_k * T_k(t).  Evaluated by
 * Clenshaw recurrence, which is both cheaper and better conditioned than summing
 * the T_k directly.
 */
static double msgOrbitChebyshev(const double *c, double t)
{
    // MSG_orbit_coefficient carries eight per axis.
    constexpr int MSG_ORBIT_COEFFS = 8;

    double b0 = 0.0, b1 = 0.0;
    for (int k = MSG_ORBIT_COEFFS - 1; k >= 1; --k) {
        const double b = 2.0 * t * b0 - b1 + c[k];
        b1 = b0;
        b0 = b;
    }
    return t * b0 - b1 + 0.5 * c[0];
}

/**
 * Rayleigh correction for the SEVIRI solar channels. See the declaration.
 *
 * The same chain as applyFCISolarCorrection, deliberately so: sun-normalise,
 * take off the atmospheric path term, then undo the two-way transmittance to
 * arrive at a surface reflectance. Only where the numbers come from differs.
 * SEVIRI channels are not in the FCI band table, so each resolves its own
 * solution by optical depth; and the geometry is already in hand, computed from
 * the prologue's orbit polynomials and the real forward-scan times, which is
 * better than what the FCI path manages with a nominal sub-satellite point.
 */
bool SegmentListGeostationary::applySEVIRISolarCorrection()
{
    // Reflectance channels only. A brightness temperature has no Rayleigh term,
    // and a BRF has already been divided by cos(sza), which the correction is
    // about to do again. IR_016 qualifies but has an optical depth of 0.001 -
    // it is here for the water test, not for its own sake.
    QList<int>                           solarSlots;
    QVector<float*>                      solarData;
    QVector<const RayleighRT::Solution*> solarSol;

    int    maskIdx    = -1;
    double maskLambda = 0.0;
    const RayleighRT::Solution *maskSol = nullptr;

    for (int k = 0; k < bands.length(); ++k) {
        if (bands.at(k).units != SEVIRI_UNIT_REF)
            continue;

        const int    chan   = bands.at(k).spectral_channel_nbr;
        const double lambda = RayleighCorrector::wavelengthSEVIRI(chan);
        if (lambda <= 0.0)
            continue;

        const RayleighRT::Solution &s =
            RayleighRT::forTau(RayleighCorrector::opticalDepthSEVIRI(chan));

        solarSlots.append(k);
        solarData.append(bands.at(k).data);
        solarSol.append(&s);

        // Longest wavelength drives the water test, as on FCI: water is far
        // darker than land toward the red, and that is the term deciding
        // whether the sea surface reflects sky into the view. Snow-covered sea
        // ice reads as open water at 1.64 um, which is wrong but rare on this
        // disc and worth less than having one rule for both instruments.
        if (lambda > maskLambda) {
            maskLambda = lambda;
            maskIdx    = solarSlots.size() - 1;
            maskSol    = &s;
        }
    }

    if (solarSlots.isEmpty()) {
        qDebug() << "SEVIRI Rayleigh: no reflectance channel in this recipe,"
                 << "nothing to correct";
        return false;
    }

    const bool useOcean = maskLambda >= RayleighCorrector::MinWaterTestLambda;
    if (!useOcean)
        qWarning() << "SEVIRI Rayleigh: longest solar channel in this recipe is too"
                   << "blue to separate water from land; sea surface not modelled";

    // Geography decides land from sea; brightness is then left with only the
    // question it is good at, whether cloud is sitting on the sea.
    QString gshhsFile;
    const bool haveGeoMask = loadShorelineMask(&gshhsFile);
    if (!haveGeoMask)
        qWarning() << "SEVIRI Rayleigh: no shoreline mask at" << gshhsFile
                   << "- falling back to the brightness test, which reads dark"
                   << "vegetation at high view angle as water";

    qDebug() << "SEVIRI Rayleigh: correcting" << solarSlots.size()
             << "channels, water test on" << maskLambda << "um";

    QVector<int> lines(3712);
    for (int i = 0; i < 3712; ++i)
        lines[i] = i;

    QtConcurrent::blockingMap(lines, [&](int line) {
        for (int pixelx = 0; pixelx < 3712; ++pixelx) {
            const int i_image = line * 3712 + pixelx;

            if (lat[i_image] == FILL_VALUE_F || lon[i_image] == FILL_VALUE_F)
                continue;   // off-disc

            const float szaDeg = sza[i_image];
            const float vzaDeg = vza[i_image];
            if (szaDeg == FILL_VALUE_F || vzaDeg == FILL_VALUE_F)
                continue;

            // Relative azimuth folded into [0, 180]; the phase function is even
            // in it, so the matching 180 degree offsets the geometry pass adds
            // to both azimuths cancel here.
            float raaDeg = fmodf(saa[i_image] - vaa[i_image], 360.0f);
            if (raaDeg < 0.0f)
                raaDeg += 360.0f;
            if (raaDeg > 180.0f)
                raaDeg = 360.0f - raaDeg;

            // Both freeze at SzaLimit, so past the terminator the amplification
            // and the path reflectance keep describing the same sun.
            const float f = RayleighCorrector::sunZenithFactor(szaDeg);
            const float w = RayleighCorrector::twilightFade(szaDeg);

            // How much of the path model to believe at this sun angle. Measured
            // on MSG discs and passed in here rather than applied inside
            // pathReflectance, because the thresholds do not carry to an
            // instrument with a different optical depth - see pathTrust.
            const float trust = RayleighCorrector::pathTrust(szaDeg);

            const bool geoWater = haveGeoMask
                                && LandSeaMask::isWater(lat[i_image], lon[i_image]);

            // How watery the pixel is, decided before anything is corrected,
            // from the longest channel against a black lower boundary.
            float water = 0.0f;
            if (useOcean && w > 0.0f
                && solarData.at(maskIdx)[i_image] != FILL_VALUE_F
                && (!haveGeoMask || geoWater)) {
                const float mb = RayleighCorrector::surfaceReflectance(
                    *maskSol, szaDeg, vzaDeg,
                    solarData.at(maskIdx)[i_image] * f
                        - RayleighCorrector::pathReflectance(
                              *maskSol, szaDeg, vzaDeg, raaDeg, 0.0f, trust),
                    trust);
                water = haveGeoMask ? RayleighCorrector::cloudFreeFraction(mb)
                                    : RayleighCorrector::waterFraction(mb);
            }

            for (int k = 0; k < solarData.size(); ++k) {
                float *buf = solarData.at(k);

                if (buf[i_image] == FILL_VALUE_F)
                    continue;

                if (w == 0.0f) {
                    buf[i_image] = 0.0f;   // night
                    continue;
                }

                const float brf = buf[i_image] * f;
                const float rho = RayleighCorrector::pathReflectance(
                    *solarSol.at(k), szaDeg, vzaDeg, raaDeg, water, trust);

                // Taking the path term off leaves the surface seen through the
                // atmosphere, not the surface. Undo the two-way transmittance
                // and the ground-to-sky bouncing to get there.
                buf[i_image] = w * RayleighCorrector::surfaceReflectance(
                    *solarSol.at(k), szaDeg, vzaDeg, brf - rho, trust);
            }
        }
    });

    return true;
}

void SegmentListGeostationary::ComposeGeoRGBRecipe(int recipe, QString tex)
{
    this->tex = tex;
    //QtConcurrent::run(doComposeGeoRGBRecipe, this, recipe);
    this->ComposeGeoRGBRecipeInThread(recipe);
}


void SegmentListGeostationary::ComposeGeoRGBRecipeInThread(int recipe)
{
    //geoindex = opts.GetGeoIndex("MET_11");
    geoindex = opts.currentgeotab;


    qDebug() << "start SegmentListGeostationary::ComposeGeoRGBRecipeInThread(int recipe)";
    qDebug() << "geoindex = " << geoindex;
    emit progressCounter(10);

    // The correction needs the same per-pixel geometry needsza asks for, so a
    // recipe that wants it gets that pass whether or not it asked for it - and
    // only while the option is on, so switching it off costs nothing.
    const bool rayleighwanted = opts.bSeviriRayleigh
                             && imageptrs->seviri_rgbrecipes[recipe].rayleigh;
    const bool needgeometry   = imageptrs->seviri_rgbrecipes[recipe].needsza
                             || rayleighwanted;
    bool rayleighapplied = false;

    QStringList redbandlist = imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(0).channels;
    QStringList greenbandlist = imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(1).channels;
    QStringList bluebandlist = imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(2).channels;
    QList<seviriunits> uniqueunitlist;
    seviriunits redunits = imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(0).units;
    seviriunits greenunits = imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(1).units;
    seviriunits blueunits = imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(2).units;
    QList<int> uniquechannelnbrlist;

    QStringList uniquebandlist;

    for(int i = 0; i < redbandlist.length(); i++)
    {
        if(!uniquebandlist.contains(redbandlist.at(i)))
        {
            uniquebandlist.append(redbandlist.at(i));
            uniqueunitlist.append(redunits);
            uniquechannelnbrlist.append(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(0).spectral_channel_nbr.at(i));
        }
    }
    for(int i = 0; i < greenbandlist.length(); i++)
    {
        if(!uniquebandlist.contains(greenbandlist.at(i)))
        {
            uniquebandlist.append(greenbandlist.at(i));
            uniqueunitlist.append(greenunits);
            uniquechannelnbrlist.append(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(1).spectral_channel_nbr.at(i));
        }
    }
    for(int i = 0; i < bluebandlist.length(); i++)
    {
        if(!uniquebandlist.contains(bluebandlist.at(i)))
        {
            uniquebandlist.append(bluebandlist.at(i));
            uniqueunitlist.append(blueunits);
            uniquechannelnbrlist.append(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(2).spectral_channel_nbr.at(i));
        }
    }


    QString recipename = imageptrs->seviri_rgbrecipes[recipe].Name;
    qDebug() << "recipename = " << recipename;
    qDebug() << "uniquebandlist contains = " << uniquebandlist.count();
    for(int i = 0; i < uniquebandlist.length(); i++)
    {
        qDebug() << "channels at " << uniquechannelnbrlist.at(i) << " = " << uniquebandlist.at(i) << " unit = " << (int)uniqueunitlist.at(i);
    }


    qDebug() << "tex = " << this->tex << " imagepath = " << this->getImagePath();
    //tex =  "2018-02-13   14:45"

    imageptrs->ResetPtrImage();

    QString directory = this->getImagePath();
    QString productid1 = opts.geosatellites.at(geoindex).searchstring.mid(6, 4);
    QString productid2 = "IR_016";
    QString timing = tex.mid(0, 4) + tex.mid(5, 2) + tex.mid(8, 2) + tex.mid(13, 2) + tex.mid(16, 2);

    qDebug() << "directory = " << directory;
    qDebug() << "productid1 = " << productid1;
    qDebug() << "productid2 = " << productid2;
    qDebug() << "timing = " << timing;

    int totalpixels = 3712 * 3712;

    if(needgeometry)
    {
        time = new double[totalpixels];
        lat = new float[totalpixels];
        lon = new float[totalpixels];
        sza = new float[totalpixels];

        snu_init_array_d(time, totalpixels, FILL_VALUE_F);
        snu_init_array_f(lat,  totalpixels, FILL_VALUE_F);
        snu_init_array_f(lon,  totalpixels, FILL_VALUE_F);
        snu_init_array_f(sza,  totalpixels, FILL_VALUE_F);

        emit progressCounter(13);

        saa = new float[totalpixels];
        vza = new float[totalpixels];
        vaa = new float[totalpixels];

        snu_init_array_f(saa,  totalpixels, FILL_VALUE_F);
        snu_init_array_f(vza,  totalpixels, FILL_VALUE_F);
        snu_init_array_f(vaa,  totalpixels, FILL_VALUE_F);

        emit progressCounter(18);

    }

    result[0] = new float[totalpixels];
    result[1] = new float[totalpixels];
    result[2] = new float[totalpixels];

    snu_init_array_f(result[0], totalpixels, FILL_VALUE_F);
    snu_init_array_f(result[1], totalpixels, FILL_VALUE_F);
    snu_init_array_f(result[2], totalpixels, FILL_VALUE_F);

    MsgFileAccess fa(directory, "H", productid1, productid2, timing);
    MsgDataAccess da;
    MSG_data prodata;
    MSG_data epidata;
    MSG_header header;

    QApplication::setOverrideCursor( Qt::WaitCursor ); // this might take time

    qDebug() << "directory = " << directory;
    da.scan(fa, prodata, epidata, header);
    emit progressCounter(20);

    double jtime_start = epidata.epilogue->product_stats.ActualScanningSummary.ForwardScanStart.get_jtime();
    double jtime_end = epidata.epilogue->product_stats.ActualScanningSummary.ForwardScanEnd.get_jtime();
    satid =  (int)header.segment_id->spacecraft_id - 321 ;
    double jtime = (jtime_start + jtime_end) / 2.;

    struct tm cdate;
    Calendar_Date(jtime, &cdate);
    double day_of_year = jtime - QSgp4Date::DateToJD(cdate.tm_year, 1, 0, true);

    qDebug() << "Julian day = " << jtime;
    qDebug() << "day_of_year = " << day_of_year;

    double jtime2;
    double jtime_start2;
    double jtime_end2;

    double slope, offset;
    bool toint;

    lon0 = prodata.prologue->image_description.ProjectionDescription.LongitudeOfSSP;

    for(int i = 0; i < uniquebandlist.length(); i++)
    {

        bandstorage newband;
        newband.listindex = i;
        newband.spectral_channel_nbr = uniquechannelnbrlist.at(i);
        prodata.prologue->radiometric_proc.get_slope_offset(newband.spectral_channel_nbr, slope, offset, toint);

        newband.data = new float[totalpixels];
        snu_init_array_f(newband.data,  totalpixels, FILL_VALUE_F);
        newband.min = 0; newband.max = 0;
        newband.directory = directory;
        newband.productid1 = productid1;
        newband.productid2 = uniquebandlist.at(i);
        newband.timing = timing;
        newband.day_of_year = day_of_year;
        newband.units = uniqueunitlist.at(i);
        newband.slope = slope;
        newband.offset = offset;
        bands.append(newband);
    }

    if(needgeometry)
    {

        /*-------------------------------------------------------------------------
        * Compute the satellite position vector in Cartesian coordinates (km).
        *-----------------------------------------------------------------------*/
        int i;
        for (i = 0; i < 100; ++i) {
            jtime_start2 = prodata.prologue->sat_status.Orbit.OrbitPoliniomal[i].StartTime.get_jtime();
            jtime_end2   = prodata.prologue->sat_status.Orbit.OrbitPoliniomal[i].EndTime.get_jtime();
            if (jtime >= jtime_start2 && jtime <= jtime_end2)
                break;
        }

        if (i == 100) {
            fprintf(stderr, "ERROR: Image time is out of range of supplied orbit polynomials\n");
            return;
        }

        double t, X, Y, Z;
        t = (jtime - (jtime_start2 + jtime_end2) / 2.) / ((jtime_end2   - jtime_start2) / 2.);

        // The prologue holds these as Chebyshev series, not as ordinary
        // polynomials: the constant term is halved and there are eight
        // coefficients, not two. Read as c0 + c1*t the satellite came out at
        // 84300 km, twice the geostationary radius, which tilted every viewing
        // zenith angle on the disc.
        X = msgOrbitChebyshev(prodata.prologue->sat_status.Orbit.OrbitPoliniomal[i].X, t);
        Y = msgOrbitChebyshev(prodata.prologue->sat_status.Orbit.OrbitPoliniomal[i].Y, t);
        Z = msgOrbitChebyshev(prodata.prologue->sat_status.Orbit.OrbitPoliniomal[i].Z, t);

        qDebug() << "satellite position" << X << Y << Z << "km, radius"
                 << sqrt(X * X + Y * Y + Z * Z)
                 << "sub-satellite longitude" << atan2(Y, X) * R2D;
        /*-------------------------------------------------------------------------
        * Compute latitude and longitude and solar and sensor zenith and azimuth
        * angles.
        *-----------------------------------------------------------------------*/

        lon0 = prodata.prologue->image_description.ProjectionDescription.LongitudeOfSSP;
        qDebug() << "longitude SSP = " << lon0;

        double mu0;
        double theta0;
        double phi0;

        quint16 seglines = header.image_structure->number_of_lines;
        quint16 columns = header.image_structure->number_of_columns;

        unsigned int i_image;

        for (int i = 0; i < 3712; ++i)
        {
            jtime2 = jtime_start + (double) i / (double) (3712 - 1) * (jtime_end - jtime_start);
            for (int j = 0; j < 3712; ++j)
            {
                i_image = i * 3712 + j;

                snu_line_column_to_lat_lon(i, j, &lat[i_image], &lon[i_image], lon0, &nav_scaling_factors_vir);

                if (lat[i_image] != FILL_VALUE_F && lon[i_image] != FILL_VALUE_F)
                {
                    time[i_image] = jtime2;

                    snu_solar_params2(jtime2, lat[i_image] * D2R, lon[i_image] * D2R, &mu0, &theta0, &phi0, NULL);
                    sza[i_image] = theta0 * R2D;
                    saa[i_image] = phi0   * R2D;

                    saa[i_image] = saa[i_image] + 180.;
                    if (saa[i_image] > 360.)
                        saa[i_image] = saa[i_image] - 360.;

                    snu_vza_and_vaa(lat[i_image], lon[i_image], 0., X, Y, Z, &vza[i_image], &vaa[i_image]);

                    vaa[i_image] = vaa[i_image] + 180.;
                    if (vaa[i_image] > 360.)
                        vaa[i_image] = vaa[i_image] - 360.;

                }
                else
                {
                    for(int k = 0; k < bands.length(); k++)
                        bands[k].data[i_image] = FILL_VALUE_F;
                }
            }
        }

        //        PrintResults(sza, "sza");
        //        PrintResults(vza, "vza");
    }

    emit progressCounter(30);

    //0 "Airmass RGB"
    //1 "Dust RGB"
    //2 "24 hours Microphysics RGB"
    //3 "Ash RGB"
    //4 "Day Microphysics RGB Summer"
    //5 "Severe Storms RGB"
    //6 "Snow RGB"
    //7 "Natural Colors RGB"
    //8 "Night Microphysics RGB";
    //9 "IR_39 sun reflected";
    //10 "Day Microphysics RGB winter"

    if(recipe != 4 && recipe != 6 && recipe != 9 && recipe != 10)
    {
        QtConcurrent::blockingMap(bands, [this] (bandstorage &data) { CalculateGeoRadiances(data); });

        //Printbands();

        // Between the radiances and the colours: the channels are physical
        // reflectances here, and still separate, which is the only point where
        // an atmospheric correction can be applied to them.
        if (rayleighwanted)
        {
            rayleighapplied = applySEVIRISolarCorrection();
            emit progressCounter(38);
        }

        bool pixelok = false;

        for(int colorindex = 0; colorindex < 3; colorindex++)
        {
            emit progressCounter(40 + colorindex * 10);

            for(int i = 0; i < imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).channels.length(); i++)
            {
                for(int j = 0; j < bands.length(); j++)
                {
                    if(bands[j].spectral_channel_nbr == imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).spectral_channel_nbr.at(i))
                    {
                        qDebug() << colorindex << " " << imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).channels.at(i) << " " <<
                                    imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).spectral_channel_nbr.at(i) << " " <<
                                    imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).subtract.at(i);
                        for (int line = 0; line < 3712; line++)
                        {
                            for (int pixelx = 0; pixelx < 3712; pixelx++)
                            {
                                int i_image = line * 3712 + pixelx;
                                pixelok = true;
                                for(int j1 = 0; j1 < bands.length();j1++)
                                {
                                    if(bands[j1].data[i_image] == FILL_VALUE_F || bands[j1].data[i_image] == FILL_VALUE_US )
                                    {
                                        pixelok = false;
                                        break;
                                    }
                                }
                                if(pixelok)
                                {
                                    if(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).subtract.at(i))
                                    {
                                        if(result[colorindex][i_image] == FILL_VALUE_F)
                                            result[colorindex][i_image] = - bands[j].data[i_image];
                                        else
                                            result[colorindex][i_image] -= bands[j].data[i_image];
                                    }
                                    else
                                    {
                                        if(result[colorindex][i_image] == FILL_VALUE_F)
                                            result[colorindex][i_image] = bands[j].data[i_image];
                                        else
                                            result[colorindex][i_image] += bands[j].data[i_image];
                                    }
                                }
                                else
                                {
                                    result[colorindex][i_image] = FILL_VALUE_F;
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    else
    {
        if(recipe == 4 || recipe == 10)
        {
            ComposeDayMicrophysicsRGB(bands[0], jtime);
        }
        else if(recipe == 6)
        {
            ComposeSnowRGB(bands[0], jtime);
        }
        else if(recipe == 9)
        {
            ComposeIR_039sunreflected(bands[0], jtime);
        }
    }
    //PrintResults();

    float resultmax[3];
    float resultmin[3];
    float resultmax_perc[3];
    float resultmin_perc[3];
    long countresultfill[3];

    for(int i = 0; i < 3; i++)
    {
        resultmin[i] = 999999999.;
        resultmax[i] = -999999999.;
        countresultfill[i] = 0;
    }

    emit progressCounter(70);

    for(int colorindex = 0; colorindex < 3; colorindex++)
    {
        for (int line = 0; line < 3712; line++)
        {
            for (int pixelx = 0; pixelx < 3712; pixelx++)
            {
                int i_image = line * 3712 + pixelx;

                if(result[colorindex][i_image] != FILL_VALUE_F)
                {
                    if(result[colorindex][i_image] < resultmin[colorindex]) resultmin[colorindex] = result[colorindex][i_image];
                    if(result[colorindex][i_image] > resultmax[colorindex]) resultmax[colorindex] = result[colorindex][i_image];
                }
                else
                    countresultfill[colorindex]++;
            }
        }
    }

    for(int colorindex = 0; colorindex < 3; colorindex++ )
    {
        qDebug() << QString("---> %1 resultmin = %2 resultmax = %3").arg(colorindex).arg(resultmin[colorindex]).arg(resultmax[colorindex]);
        qDebug() << QString("---> countresultfill = %1").arg(countresultfill[colorindex]);
    }

    QRgb *row_col;
    float red, green, blue;
    imageptrs->InitializeImageGeostationary(opts.geosatellites.at(geoindex).imagewidth, opts.geosatellites.at(geoindex).imageheight);


    for(int colorindex = 0; colorindex < 3; colorindex++)
    {
        // A corrected colour is a physical surface reflectance, so it is
        // stretched over the recipe's own range instead of over the scene
        // min/max. Scene-relative would be actively wrong here: the sun-zenith
        // normalisation amplifies a twilight cloud by up to eight times, and
        // that one pixel would set the white point for the whole disc.
        const bool absolutestretch = rayleighapplied ||
            imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).dimension == "K";

        for (int line = 0; line < 3712; line++)
        {
            for (int pixelx = 0; pixelx < 3712; pixelx++)
            {
                int i_image = line * 3712 + pixelx;
                if(result[colorindex][i_image] != FILL_VALUE_F )
                {
                    if(absolutestretch)
                    {
                        if(result[colorindex][i_image] > imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).rangeto )
                            result[colorindex][i_image] = imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).rangeto;
                        if(result[colorindex][i_image] < imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).rangefrom )
                            result[colorindex][i_image] = imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).rangefrom;
                    }
                    if(!absolutestretch && imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).dimension == "%")
                    {
                        //both positive
                        resultmin_perc[colorindex] = resultmin[colorindex]*imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).rangefrom;
                        resultmax_perc[colorindex] = resultmax[colorindex]*imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).rangeto;

                        if(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).rangefrom == 0)
                        {
                            if(result[colorindex][i_image] > resultmax_perc[colorindex])
                                result[colorindex][i_image] = resultmax_perc[colorindex];
                        }
                        else if(result[colorindex][i_image] < 0)
                        {
                            if(result[colorindex][i_image] < - resultmin_perc[colorindex])
                                result[colorindex][i_image] = - resultmin_perc[colorindex];
                        }
                        else if(result[colorindex][i_image] > 0)
                        {
                            if(result[colorindex][i_image] > resultmax_perc[colorindex])
                                result[colorindex][i_image] = resultmax_perc[colorindex];
                        }

                    }
                }
            }
        }
    }

    for(int colorindex = 0; colorindex < 3; colorindex++ )
    {
        const bool absolutestretch = rayleighapplied ||
            imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).dimension == "K";

        if(absolutestretch)
        {
            resultmin[colorindex] = imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).rangefrom;
            resultmax[colorindex] = imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).rangeto;
        }
        else if(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(colorindex).dimension == "%")
        {
            resultmin[colorindex] = - resultmin_perc[colorindex];
            resultmax[colorindex] = resultmax_perc[colorindex];
        }
    }

    emit progressCounter(80);

    for(int colorindex = 0; colorindex < 3; colorindex++ )
        qDebug() << QString("%1 resultmin = %2 resultmax = %3").arg(colorindex).arg(resultmin[colorindex]).arg(resultmax[colorindex]);


    //    for (int line = 0; line < 3712; line++)
    //    {
    //        row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(3711 - line);
    //        for (int pixelx = 0; pixelx < 3712; pixelx++)
    //        {
    //            int i_image = line * 3712 + pixelx;

    //            if(result[0][i_image] == FILL_VALUE_F || result[1][i_image] == FILL_VALUE_F || result[2][i_image] == FILL_VALUE_F )
    //            {
    //                red = 0.0;
    //                green = 0.0;
    //                blue = 0.0;
    //            }
    //            else
    //            {
    //                if(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(0).inverse.at(0))
    //                    red   = 255.0 - 255.0 * pow((result[0][i_image] - resultmin[0]) / (resultmax[0] - resultmin[0]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(0).gamma);
    //                else
    //                    red   = 255.0 * pow((result[0][i_image] - resultmin[0]) / (resultmax[0] - resultmin[0]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(0).gamma);
    //                if(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(1).inverse.at(0))
    //                    green = 255.0 - 255.0 * pow((result[1][i_image] - resultmin[1]) / (resultmax[1] - resultmin[1]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(1).gamma);
    //                else
    //                    green = 255.0 * pow((result[1][i_image] - resultmin[1]) / (resultmax[1] - resultmin[1]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(1).gamma);
    //                if(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(2).inverse.at(0))
    //                    blue  = 255 - 255.0 * pow((result[2][i_image] - resultmin[2]) / (resultmax[2] - resultmin[2]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(2).gamma);
    //                else
    //                    blue  = 255.0 * pow((result[2][i_image] - resultmin[2]) / (resultmax[2] - resultmin[2]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(2).gamma);
    //            }
    //            int i_image1 = (3711 - line) * 3712 + (3711 - pixelx);

    //            imageptrs->ptrimageRGBRecipeRed[i_image1] = (quint8)red;
    //            imageptrs->ptrimageRGBRecipeGreen[i_image1] = (quint8)green;
    //            imageptrs->ptrimageRGBRecipeBlue[i_image1] = (quint8)blue;

    //            row_col[3711 - pixelx] = qRgb((int)red, (int)green, (int)blue);
    //        }
    //    }


    for (int line = (opts.geosatellites.at(geoindex).rss ? 5 * 464 : 0); line < 3712; line++)
    {
        row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(opts.geosatellites.at(geoindex).rss ? 8 * 464 - 1 - line : 3711 - line);
        for (int pixelx = 0; pixelx < 3712; pixelx++)
        {
            int i_image = line * 3712 + pixelx;

            if(result[0][i_image] == FILL_VALUE_F || result[1][i_image] == FILL_VALUE_F || result[2][i_image] == FILL_VALUE_F )
            {
                red = 0.0;
                green = 0.0;
                blue = 0.0;
            }
            else
            {
                if(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(0).inverse.at(0))
                    red   = 255.0 - 255.0 * pow((result[0][i_image] - resultmin[0]) / (resultmax[0] - resultmin[0]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(0).gamma);
                else
                    red   = 255.0 * pow((result[0][i_image] - resultmin[0]) / (resultmax[0] - resultmin[0]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(0).gamma);
                if(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(1).inverse.at(0))
                    green = 255.0 - 255.0 * pow((result[1][i_image] - resultmin[1]) / (resultmax[1] - resultmin[1]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(1).gamma);
                else
                    green = 255.0 * pow((result[1][i_image] - resultmin[1]) / (resultmax[1] - resultmin[1]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(1).gamma);
                if(imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(2).inverse.at(0))
                    blue  = 255 - 255.0 * pow((result[2][i_image] - resultmin[2]) / (resultmax[2] - resultmin[2]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(2).gamma);
                else
                    blue  = 255.0 * pow((result[2][i_image] - resultmin[2]) / (resultmax[2] - resultmin[2]), 1.0/imageptrs->seviri_rgbrecipes[recipe].Colorvector.at(2).gamma);
            }
            int i_image1 = (3711 - line) * 3712 + (3711 - pixelx);

            imageptrs->ptrimageRGBRecipeRed[i_image1] = (quint8)red;
            imageptrs->ptrimageRGBRecipeGreen[i_image1] = (quint8)green;
            imageptrs->ptrimageRGBRecipeBlue[i_image1] = (quint8)blue;

            row_col[3711 - pixelx] = qRgb((int)red, (int)green, (int)blue);
        }
    }


    qDebug() << "Kind of image = " << kindofimage;
    emit signalcomposefinished(kindofimage, geoindex);
    emit progressCounter(100);

    //////////////////////////////////////////////////
    // Cleaup
    //////////////////////////////////////////////////

    //    delete [] pixelsRed;
    //    delete [] pixelsGreen;
    //    delete [] pixelsBlue;

    for(int i = 0; i < uniquebandlist.length(); i++)
    {
        delete [] bands[i].data;
    }

    bands.clear();

    if(needgeometry)
    {
        delete [] time;
        delete [] lat;
        delete [] lon;
        delete [] sza;
        delete [] saa;
        delete [] vza;
        delete [] vaa;
    }

    delete [] result[0];
    delete [] result[1];
    delete [] result[2];

    qDebug() << "CreateRGBrecipeImageThread Finished !";
}


void SegmentListGeostationary::ComposeDayMicrophysicsRGB(bandstorage &bs, double julian_day)
{

    // Red   VIS008    0 --> 100   % Gamma 1.0
    // Green IR3.9Refl 0 --> 60    % Gamma 2.5
    // Blue  IR10.8    203 --> 323 K Gamma 1.0

    //VIS006 1
    //VIS008 2
    //IR_016 3
    //IR_039 4
    //WV_062 5
    //WV_073 6
    //IR_087 7
    //IR_097 8
    //IR_108 9
    //IR_120 10
    //IR_134 11

    // REFL(IR3.9) = 100 * (Rtot - Rtherm)/(TOARAD - Rtherm)
    //
    int totalpixels = 3712 * 3712;

    float *ref008 = new float[totalpixels];
    float *rad039  = new float[totalpixels];
    float *rad039_from_bt108  = new float[totalpixels];
    float *rad039_corr  = new float[totalpixels];
    float *bt108  = new float[totalpixels];
    float *bt134  = new float[totalpixels];
    float *r_therm  = new float[totalpixels];
    float *toarad = new float[totalpixels];

    snu_init_array_f(ref008, totalpixels, FILL_VALUE_F);
    snu_init_array_f(rad039,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(rad039_from_bt108,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(rad039_corr,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(bt108, totalpixels, FILL_VALUE_F);
    snu_init_array_f(bt134,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(r_therm,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(toarad,  totalpixels, FILL_VALUE_F);

    GetRadBT(SEVIRI_UNIT_REF, 2, bs, ref008);

    emit progressCounter(45);

    //PrintResults(ref008, "ref008");

    qDebug() << "scanning ir_108";

    GetRadBT(SEVIRI_UNIT_BT, 9, bs, bt108);

    emit progressCounter(50);

    GetRadBT(SEVIRI_UNIT_BT, 11, bs, bt134);

    //PrintResults(bt134, "bt134");

    emit progressCounter(55);

    qDebug() << "get radiance for ir_039";

    GetRadBT(SEVIRI_UNIT_RAD, 4, bs, rad039);

    qDebug() << "calculating radiance ir_039 from bt108";

    // Radiance from IR_039 channel = 4
    // using bt108 and parameters from IR_039
    int channel = 4;
    double a = bt_A[satid][channel - 1];
    double b = bt_B[satid][channel - 1];
    double nu = bt_nu_c[satid][channel - 1];
    double nu3 = nu * nu * nu;
    const double c1 = 1.19104e-5; // [mW m^-2 sr^-1 (cm^-1)^-4
    const double c2 = 1.43877; // K (cm^-1)^-1

    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (bt108[i_image] != FILL_VALUE_F && bt108[i_image] > 0)
            {
                rad039_from_bt108[i_image] =  c1 * nu3 / (exp( c2 * nu / (a * bt108[i_image] + b)) - 1);
            }
        }
    }

    emit progressCounter(60);

    //PrintResults(rad039, "calculating radiance ir_039");

    qDebug() << "calculating co2 correction";

    //CO2 correction
    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (bt108[i_image] != FILL_VALUE_F && bt108[i_image] > 0)
            {
                rad039_corr[i_image] =  pow((bt108[i_image] - 0.25 * (bt108[i_image] - bt134[i_image])), 4.0) / pow(bt108[i_image], 4.0);
            }
        }
    }

    //PrintResults(rad039_corr, "calculating co2 correction");

    qDebug() << "calculating r_therm";

    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (rad039_from_bt108[i_image] != FILL_VALUE_F && rad039_from_bt108[i_image] > 0 && rad039_corr[i_image] != FILL_VALUE_F && rad039_corr[i_image] > 0)
            {
                r_therm[i_image] =  rad039_from_bt108[i_image] * rad039_corr[i_image];
                if(r_therm[i_image] > rad039[i_image])
                    r_therm[i_image] = rad039[i_image];
            }
        }
    }

    //PrintResults(r_therm, "calculating r_therm");

    qDebug() << "calculating co2 correction solar constant";

    //The CO2-corrected, solar constant at the Top of the Atmosphere
    //in Channel 04 (IR3.9)
    double ESD = 1.0 - 0.0167 * cos( 2 * PIE * (julian_day - 3)/ 365.0);
    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;
            if (rad039_corr[i_image] != FILL_VALUE_F && rad039_corr[i_image] > 0 && sza[i_image] < 89.0 && vza[i_image] < 89.0)
            {
                toarad[i_image] =  4.92 / ESD * ESD;
                float costeta = cos(sza[i_image] * D2R);
                float cossat = cos(vza[i_image] * D2R);
                toarad[i_image] *= costeta;

                toarad[i_image] *= exp(-(1.0 - rad039_corr[i_image]));
                toarad[i_image] *= exp(-(1.0 - rad039_corr[i_image]) * costeta / cossat);

            }
        }
    }

    //PrintResults(toarad, "calculating co2 correction solar constant");

    emit progressCounter(65);

    qDebug() << "calculating result";

    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (rad039[i_image] != FILL_VALUE_F && rad039[i_image] > 0 && vza[i_image] < 89.0)
            {
                result[0][i_image] =  ref008[i_image];
                //                result[1][i_image] =  100 * (rad039[i_image] - r_therm[i_image]) / (toarad[i_image] - r_therm[i_image]);
                result[1][i_image] =  100 * (rad039[i_image] - r_therm[i_image]); // / cos(vza[i_image] * D2R);
                result[2][i_image] =  bt108[i_image];
            }
        }
    }

    delete [] ref008;
    delete [] rad039;
    delete [] rad039_from_bt108;
    delete [] rad039_corr;
    delete [] bt108;
    delete [] bt134;
    delete [] r_therm;
    delete [] toarad;

}

void SegmentListGeostationary::GetRadBT(int unit, int channel, bandstorage &bs, float *container)
{

    //VIS008
    MsgFileAccess fa(bs.directory, "H", bs.productid1, getSeviribandfromChannel(channel), bs.timing);
    MsgDataAccess da;
    MSG_header header;
    MSG_data prodata;
    MSG_data epidata;

    da.scan(fa, prodata, epidata, header);

    double slope, offset;
    bool toint;
    prodata.prologue->radiometric_proc.get_slope_offset(channel, slope, offset, toint);

    for (size_t j = 0; j < da.segnames.size(); ++j)
    {
        std::cout << "Segment " << j << ": ";
        MSG_data* d = da.segment(j);
        if (!d)
        {
            std::cout << "missing.\n";
            continue;
        } else {
            for (size_t k = 0; k < da.npixperseg; ++k)
            {
                if(d->image->data[k] > 0)
                {
                    container[j*da.npixperseg + k] = d->image->data[k];
                }
            }
            std::cout << std::flush;
        }
    }

    double a = PIE / snu_solar_distance_factor2(bs.day_of_year);
    double b = a / band_solar_irradiance[satid][channel - 1];
    const double c1 = 1.19104e-5; // [mW m^-2 sr^-1 (cm^-1)^-4
    const double c2 = 1.43877; // K (cm^-1)^-1

    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if(unit == SEVIRI_UNIT_REF || unit == SEVIRI_UNIT_BRF)
            {
                if (container[i_image] != FILL_VALUE_F && container[i_image] > 0)
                {
                    if(sza[i_image] >= 0. && sza[i_image] < 89.)
                    {
                        double R = container[i_image] * slope + offset;
                        container[i_image] = b * R;
                        if(unit == SEVIRI_UNIT_BRF)
                            container[i_image] /= cos(sza[i_image] * D2R);
                        container[i_image] = container[i_image] < 0 ? 0 : container[i_image];
                    }
                    else
                        container[i_image] = FILL_VALUE_F;
                }
            }
            else if(unit == SEVIRI_UNIT_BT)
            {

                double nu = bt_nu_c[satid][channel - 1];
                double nu3 = nu * nu * nu;

                double a = bt_A[satid][channel - 1];
                double b = bt_B[satid][channel - 1];

                if (container[i_image] != FILL_VALUE_F && container[i_image] > 0)
                {
                    double L = container[i_image] * slope + offset;

                    container[i_image] =  (c2 * nu / log(1. + nu3 * c1 / L) - b) / a;
                }
            }
            else if(unit == SEVIRI_UNIT_RAD)
            {
                if (container[i_image] != FILL_VALUE_F && container[i_image] > 0)
                {
                    double L = container[i_image] * slope + offset;
                    container[i_image] =  L;
                }
            }

        }

    }
}

void SegmentListGeostationary::ComposeSnowRGB(bandstorage &bs, double julian_day)
{
    // Red   VIS008    0 --> 100   % Gamma 1.7
    // Green IR_016    0 --> 70    % Gamma 1.7
    // Blue  IR3.9Refl 0 --> 30    % Gamma 1.7
    //VIS006 1
    //VIS008 2
    //IR_016 3
    //IR_039 4
    //WV_062 5
    //WV_073 6
    //IR_087 7
    //IR_097 8
    //IR_108 9
    //IR_120 10
    //IR_134 11

    int totalpixels = 3712 * 3712;

    float *ref008 = new float[totalpixels];
    float *ref016 = new float[totalpixels];
    float *rad039  = new float[totalpixels];
    float *rad039_from_bt108  = new float[totalpixels];
    float *rad039_corr  = new float[totalpixels];
    float *bt108  = new float[totalpixels];
    float *bt134  = new float[totalpixels];
    float *r_therm  = new float[totalpixels];
    float *toarad = new float[totalpixels];

    snu_init_array_f(ref008, totalpixels, FILL_VALUE_F);
    snu_init_array_f(ref016, totalpixels, FILL_VALUE_F);
    snu_init_array_f(rad039,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(rad039_from_bt108,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(rad039_corr,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(bt108, totalpixels, FILL_VALUE_F);
    snu_init_array_f(bt134,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(r_therm,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(toarad,  totalpixels, FILL_VALUE_F);

    GetRadBT(SEVIRI_UNIT_REF, 2, bs, ref008);

    emit progressCounter(45);

    GetRadBT(SEVIRI_UNIT_REF, 3, bs, ref016);

    emit progressCounter(48);

    GetRadBT(SEVIRI_UNIT_BT, 9, bs, bt108);

    emit progressCounter(50);

    GetRadBT(SEVIRI_UNIT_BT, 11, bs, bt134);

    emit progressCounter(55);

    GetRadBT(SEVIRI_UNIT_RAD, 4, bs, rad039);

    // Radiance from IR_039 channel = 4
    // using bt108 and parameters from IR_039
    int channel = 4;
    double a = bt_A[satid][channel - 1];
    double b = bt_B[satid][channel - 1];
    double nu = bt_nu_c[satid][channel - 1];
    double nu3 = nu * nu * nu;
    const double c1 = 1.19104e-5; // [mW m^-2 sr^-1 (cm^-1)^-4
    const double c2 = 1.43877; // K (cm^-1)^-1

    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (bt108[i_image] != FILL_VALUE_F && bt108[i_image] > 0)
            {
                rad039_from_bt108[i_image] =  c1 * nu3 / (exp( c2 * nu / (a * bt108[i_image] + b)) - 1);
            }
        }
    }

    emit progressCounter(60);

    //CO2 correction
    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (bt108[i_image] != FILL_VALUE_F && bt108[i_image] > 0)
            {
                rad039_corr[i_image] =  pow((bt108[i_image] - 0.25 * (bt108[i_image] - bt134[i_image])), 4.0) / pow(bt108[i_image], 4.0);
            }
        }
    }

    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (rad039_from_bt108[i_image] != FILL_VALUE_F && rad039_from_bt108[i_image] > 0 && rad039_corr[i_image] != FILL_VALUE_F && rad039_corr[i_image] > 0)
            {
                r_therm[i_image] =  rad039_from_bt108[i_image] * rad039_corr[i_image];
                if(r_therm[i_image] > rad039[i_image])
                    r_therm[i_image] = rad039[i_image];
            }
        }
    }

    //The CO2-corrected, solar constant at the Top of the Atmosphere
    //in Channel 04 (IR3.9)
    double ESD = 1.0 - 0.0167 * cos( 2 * PIE * (julian_day - 3)/ 365.0);
    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;
            if (rad039_corr[i_image] != FILL_VALUE_F && rad039_corr[i_image] > 0 && sza[i_image] < 89.0 && vza[i_image] < 89.0)
            {
                toarad[i_image] =  4.92 / ESD * ESD;
                float costeta = cos(sza[i_image] * D2R);
                float cossat = cos(vza[i_image] * D2R);
                toarad[i_image] *= costeta;

                toarad[i_image] *= exp(-(1.0 - rad039_corr[i_image]));
                toarad[i_image] *= exp(-(1.0 - rad039_corr[i_image]) * costeta / cossat);

            }
        }
    }

    emit progressCounter(65);

    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (rad039[i_image] != FILL_VALUE_F && rad039[i_image] > 0 && vza[i_image] < 89.0)
            {
                result[0][i_image] =  ref008[i_image];
                result[1][i_image] =  ref016[i_image];
                result[2][i_image] =  100 * (rad039[i_image] - r_therm[i_image]); // / cos(vza[i_image] * D2R);
            }
        }
    }

    delete [] ref008;
    delete [] ref016;
    delete [] rad039;
    delete [] rad039_from_bt108;
    delete [] rad039_corr;
    delete [] bt108;
    delete [] bt134;
    delete [] r_therm;
    delete [] toarad;

}

void SegmentListGeostationary::ComposeIR_039sunreflected(bandstorage &bs, double julian_day)
{

    //VIS006 1
    //VIS008 2
    //IR_016 3
    //IR_039 4
    //WV_062 5
    //WV_073 6
    //IR_087 7
    //IR_097 8
    //IR_108 9
    //IR_120 10
    //IR_134 11

    // REFL(IR3.9) = 100 * (Rtot - Rtherm)/(TOARAD - Rtherm)
    //
    int totalpixels = 3712 * 3712;

    float *rad039  = new float[totalpixels];
    float *rad039_from_bt108  = new float[totalpixels];
    float *rad039_corr  = new float[totalpixels];
    float *bt108  = new float[totalpixels];
    float *bt134  = new float[totalpixels];
    float *r_therm  = new float[totalpixels];
    float *toarad = new float[totalpixels];

    snu_init_array_f(rad039,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(rad039_from_bt108,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(rad039_corr,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(bt108, totalpixels, FILL_VALUE_F);
    snu_init_array_f(bt134,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(r_therm,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(toarad,  totalpixels, FILL_VALUE_F);


    emit progressCounter(45);

    qDebug() << "scanning ir_108";

    GetRadBT(SEVIRI_UNIT_BT, 9, bs, bt108);

    emit progressCounter(50);

    GetRadBT(SEVIRI_UNIT_BT, 11, bs, bt134);

    //PrintResults(bt134, "bt134");

    emit progressCounter(55);

    qDebug() << "get radiance for ir_039";

    GetRadBT(SEVIRI_UNIT_RAD, 4, bs, rad039);

    qDebug() << "calculating radiance ir_039 from bt108";

    // Radiance from IR_039 channel = 4
    // using bt108 and parameters from IR_039
    int channel = 4;
    double a = bt_A[satid][channel - 1];
    double b = bt_B[satid][channel - 1];
    double nu = bt_nu_c[satid][channel - 1];
    double nu3 = nu * nu * nu;
    const double c1 = 1.19104e-5; // [mW m^-2 sr^-1 (cm^-1)^-4
    const double c2 = 1.43877; // K (cm^-1)^-1

    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (bt108[i_image] != FILL_VALUE_F && bt108[i_image] > 0)
            {
                rad039_from_bt108[i_image] =  c1 * nu3 / (exp( c2 * nu / (a * bt108[i_image] + b)) - 1);
            }
        }
    }

    emit progressCounter(60);

    qDebug() << "calculating co2 correction";

    //CO2 correction
    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (bt108[i_image] != FILL_VALUE_F && bt108[i_image] > 0)
            {
                rad039_corr[i_image] =  pow((bt108[i_image] - 0.25 * (bt108[i_image] - bt134[i_image])), 4.0) / pow(bt108[i_image], 4.0);
            }
        }
    }

    qDebug() << "calculating r_therm";

    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (rad039_from_bt108[i_image] != FILL_VALUE_F && rad039_from_bt108[i_image] > 0 && rad039_corr[i_image] != FILL_VALUE_F && rad039_corr[i_image] > 0)
            {
                r_therm[i_image] =  rad039_from_bt108[i_image] * rad039_corr[i_image];
                if(r_therm[i_image] > rad039[i_image])
                    r_therm[i_image] = rad039[i_image];
            }
        }
    }

    qDebug() << "calculating co2 correction solar constant";

    //The CO2-corrected, solar constant at the Top of the Atmosphere
    //in Channel 04 (IR3.9)
    double ESD = 1.0 - 0.0167 * cos( 2 * PIE * (julian_day - 3)/ 365.0);
    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;
            if (rad039_corr[i_image] != FILL_VALUE_F && rad039_corr[i_image] > 0 && sza[i_image] < 89.0 && vza[i_image] < 89.0)
            {
                toarad[i_image] =  4.92 / ESD * ESD;
                float costeta = cos(sza[i_image] * D2R);
                float cossat = cos(vza[i_image] * D2R);
                toarad[i_image] *= costeta;

                toarad[i_image] *= exp(-(1.0 - rad039_corr[i_image]));
                toarad[i_image] *= exp(-(1.0 - rad039_corr[i_image]) * costeta / cossat);

            }
        }
    }


    emit progressCounter(65);

    qDebug() << "calculating result";

    for (int j = 0; j < 3712; ++j)
    {
        for (int k = 0; k < 3712; ++k)
        {
            int i_image = j * 3712 + k;

            if (rad039[i_image] != FILL_VALUE_F && rad039[i_image] > 0 && vza[i_image] < 89.0)
            {
                result[0][i_image] =  100 * (rad039[i_image] - r_therm[i_image]);
                result[1][i_image] =  result[0][i_image];
                result[2][i_image] =  result[0][i_image];
            }
        }
    }

    delete [] rad039;
    delete [] rad039_from_bt108;
    delete [] rad039_corr;
    delete [] bt108;
    delete [] bt134;
    delete [] r_therm;
    delete [] toarad;

}

void SegmentListGeostationary::Printbands()
{
    for(int k = 0; k < bands.length(); k++)
    {
        std::cout << "band " << k << " " << bands[k].productid2.toStdString() << std::endl;
        for (int i = 1000; i < 1000 + 10; ++i)
        {
            for (int j = 1856; j < 1856 + 10; ++j)
            {
                int i_image = i * 3712 + j;

                std::cout << bands[k].data[i_image] << " ";
            }
            std::cout << std::endl;
        }
        std::cout << std::endl;
    }

    //    std::cout << "sza " << std::endl;
    //    for (int i = 1000; i < 1000 + 10; ++i)
    //    {
    //        for (int j = 1856; j < 1856 + 10; ++j)
    //        {
    //            int i_image = i * 3712 + j;

    //            std::cout << sza[i_image] << " ";
    //        }
    //        std::cout << std::endl;
    //    }

}

void SegmentListGeostationary::PrintResults()
{
    for(int k = 0; k < 3; k++)
    {
        std::cout << "color " << k << std::endl;
        for (int i = 1000; i < 1000 + 10; ++i)
        {
            for (int j = 1856; j < 1856 + 10; ++j)
            {
                int i_image = i * 3712 + j;

                std::cout << result[k][i_image] << " ";
            }
            std::cout << std::endl;
        }
        std::cout << std::endl;
    }
}

void SegmentListGeostationary::PrintResults(float *ptr, QString title)
{

    int fromY = 1856;
    int fromX = 20;
    std::cout << title.toStdString() << std::endl;
    for (int y = fromY; y < fromY + 10; ++y)
    {
        for (int x = fromX; x < fromX + 30; ++x)
        {
            int i_image = y * 3712 + x;

            std::cout << ptr[i_image] << " ";
        }
        std::cout << std::endl;
    }
    std::cout << std::endl << std::flush;

}

void SegmentListGeostationary::CalculateGeoRadiances(bandstorage &bs)
{
    qDebug() << QString("ComposeGeoRGBRecipe %1 %2").arg(bs.listindex).arg(bs.productid2);

    MsgFileAccess fac(bs.directory, "H", bs.productid1, bs.productid2, bs.timing);
    MsgDataAccess da;
    MSG_header header;

    da.scan(fac, header);
    MSG_SAMPLE compmin = 0xffff, compmax = 0;
    for (size_t j = 0; j < da.segnames.size(); ++j)
    {
        std::cout << "Segment " << j << ": ";
        MSG_data* d = da.segment(j);
        MSG_SAMPLE min = 0xffff, max = 0;
        if (!d)
        {
            std::cout << "missing.\n";
            continue;
        } else {
            for (size_t k = 0; k < da.npixperseg; ++k)
            {
                if(d->image->data[k] > 0)
                {
                    bands[bs.listindex].data[j*da.npixperseg + k] = d->image->data[k];
                    if (d->image->data[k] < min) min = d->image->data[k];
                    if (d->image->data[k] > max) max = d->image->data[k];
                }
            }
            std::cout << "min " << min << " max " << max << std::endl;
        }
        if (min < compmin) compmin = min;
        if (max > compmax) compmax = max;
    }
    std::cout << "compmin = " << compmin << " compmax = " << compmax << std::endl;
    bands[bs.listindex].min = (float)compmin;
    bands[bs.listindex].max = (float)compmax;


    /*-------------------------------------------------------------------------
    * Compute radiance for the bands requested.
    *
    * Ref: PDF_TEN_05105_MSG_IMG_DATA, Page 26
    *-----------------------------------------------------------------------*/

    double slope, offset;
    bool toint;

    if(bands[bs.listindex].units == SEVIRI_UNIT_RAD) // mW*pow(m,-2)*pow(sr,-1)*pow(pow(cm,-1)), -1)
    {
        bands[bs.listindex].min = std::numeric_limits<float>::max();
        bands[bs.listindex].max = std::numeric_limits<float>::min();
        for (int j = 0; j < 3712; ++j)
        {
            for (int k = 0; k < 3712; ++k)
            {
                int i_image = j * 3712 + k;

                if (bands[bs.listindex].data[i_image] != FILL_VALUE_F && bands[bs.listindex].data[i_image] > 0)
                {
                    bands[bs.listindex].data[i_image] = bands[bs.listindex].data[i_image] * bs.slope + bs.offset;
                    bands[bs.listindex].data[i_image] = bands[bs.listindex].data[i_image] < 0 ? 0 : bands[bs.listindex].data[i_image];
                    if(bands[bs.listindex].data[i_image] < bands[bs.listindex].min) bands[bs.listindex].min = bands[bs.listindex].data[i_image];
                    if(bands[bs.listindex].data[i_image] > bands[bs.listindex].max) bands[bs.listindex].max = bands[bs.listindex].data[i_image];
                }
            }
        }
    }


    if(bands[bs.listindex].units == SEVIRI_UNIT_RAD)
    {
        qDebug() << QString("Radiances %1 minimum = %2 maximum = %3").arg(bands[bs.listindex].productid2).arg(bands[bs.listindex].min).arg(bands[bs.listindex].max);
    }

    /*-------------------------------------------------------------------------
    * Compute reflectance or bidirectional reflectance factor (BRF) for the
    * bands requested.
    *
    * Ref: PDF_MSG_SEVIRI_RAD2REFL, Page 8
    *-----------------------------------------------------------------------*/
    //double dd = 1. / sqrt(snu_solar_distance_factor2(day_of_year)); // distance earth-sun
    //double a = PIE * dd * dd;
    double a = PIE / snu_solar_distance_factor2(bs.day_of_year);

    int satid =  (int)header.segment_id->spacecraft_id - 321 ;

    if (bands[bs.listindex].units == SEVIRI_UNIT_REF || bands[bs.listindex].units == SEVIRI_UNIT_BRF)
    {
        bands[bs.listindex].min = std::numeric_limits<float>::max();
        bands[bs.listindex].max = std::numeric_limits<float>::min();

        double b = a / band_solar_irradiance[satid][bands[bs.listindex].spectral_channel_nbr - 1];

        for (int j = 0; j < 3712; ++j)
        {
            for (int k = 0; k < 3712; ++k)
            {
                int i_image = j * 3712 + k;

                if (bands[bs.listindex].units == SEVIRI_UNIT_BRF && bands[bs.listindex].data[i_image] != FILL_VALUE_F && bands[bs.listindex].data[i_image] > 0)
                {
                    if(sza[i_image] >= 0. && sza[i_image] < 89.0)
                    {
                        double R = bands[bs.listindex].data[i_image] * bs.slope + bs.offset;

                        bands[bs.listindex].data[i_image] = b * R;

                        if (bands[bs.listindex].units == SEVIRI_UNIT_BRF)
                            bands[bs.listindex].data[i_image] /= cos(sza[i_image] * D2R);

                        bands[bs.listindex].data[i_image] = bands[bs.listindex].data[i_image] < 0.0 ? 0.0 : bands[bs.listindex].data[i_image];

                        if(bands[bs.listindex].data[i_image] < bands[bs.listindex].min) bands[bs.listindex].min = bands[bs.listindex].data[i_image];
                        if(bands[bs.listindex].data[i_image] > bands[bs.listindex].max) bands[bs.listindex].max = bands[bs.listindex].data[i_image];
                    }
                    else
                        bands[bs.listindex].data[i_image] = FILL_VALUE_F;
                }
                else if (bands[bs.listindex].units == SEVIRI_UNIT_REF && bands[bs.listindex].data[i_image] != FILL_VALUE_F && bands[bs.listindex].data[i_image] > 0)
                {
                    double R = bands[bs.listindex].data[i_image] * bs.slope + bs.offset;

                    bands[bs.listindex].data[i_image] = b * R;

                    if(bands[bs.listindex].data[i_image] < bands[bs.listindex].min) bands[bs.listindex].min = bands[bs.listindex].data[i_image];
                    if(bands[bs.listindex].data[i_image] > bands[bs.listindex].max) bands[bs.listindex].max = bands[bs.listindex].data[i_image];
                }
            }
        }
    }

    const double c1 = 1.19104e-5; // [mW m^-2 sr^-1 (cm^-1)^-4
    const double c2 = 1.43877; // K (cm^-1)^-1

    /*-------------------------------------------------------------------------
    * Compute brightness temperature for the bands requested.
    *
    * Ref: PDF_TEN_05105_MSG_IMG_DATA, Page 26
    * Ref: The Conversion from Effective Radiances
    *      to Equivalent Brightness Temperatures (EUM/MET/TEN/11/0569)
    *-----------------------------------------------------------------------*/
    if (bands[bs.listindex].units == SEVIRI_UNIT_BT)
    {
        bands[bs.listindex].min = std::numeric_limits<float>::max();
        bands[bs.listindex].max = std::numeric_limits<float>::min();

        qDebug() << bands[bs.listindex].spectral_channel_nbr << " " << bands[bs.listindex].productid2 << " slope = " << bs.slope << " offset = " << bs.offset;
        /*
             nu = 1.e4 / channel_center_wavelength[d->image.band_ids[bs.listindex] - 1];
*/
        double nu = bt_nu_c[satid][bands[bs.listindex].spectral_channel_nbr - 1];
        double nu3 = nu * nu * nu;

        double a = bt_A[satid][bands[bs.listindex].spectral_channel_nbr - 1];
        double b = bt_B[satid][bands[bs.listindex].spectral_channel_nbr - 1];

        for (int j = 0; j < 3712; ++j)
        {
            for (int k = 0; k < 3712; ++k)
            {
                int i_image = j * 3712 + k;

                if (bands[bs.listindex].data[i_image] != FILL_VALUE_F && bands[bs.listindex].data[i_image] > 0)
                {
                    double L = bands[bs.listindex].data[i_image] * bs.slope + bs.offset;

                    bands[bs.listindex].data[i_image] =  (c2 * nu / log(1. + nu3 * c1 / L) - b) / a;

                    if(bands[bs.listindex].data[i_image] < bands[bs.listindex].min) bands[bs.listindex].min = bands[bs.listindex].data[i_image];
                    if(bands[bs.listindex].data[i_image] > bands[bs.listindex].max) bands[bs.listindex].max = bands[bs.listindex].data[i_image];
                }
            }
        }
    }

    qDebug() << QString("%1 minimum = %2 maximum = %3").arg(bands[bs.listindex].productid2).arg(bands[bs.listindex].min).arg(bands[bs.listindex].max);

}

void SegmentListGeostationary::CalculateLonLat()
{
    unsigned int i_image;
    int totalpixels = 3712 * 3712;

    lon = new float[totalpixels];
    lat = new float[totalpixels];
    snu_init_array_f(lon,  totalpixels, FILL_VALUE_F);
    snu_init_array_f(lat,  totalpixels, FILL_VALUE_F);

    pixgeoConversion pixconv;

    double templat;
    double templon;


    //    for (int y = 0; y < 3712; ++y)
    //    {
    //        for (int x = 0; x < 3712; ++x)
    //        {
    //            i_image = y * 3712 + x;

    //            if(pixconv.pixcoord2geocoord( lon0, x, y, nav_scaling_factors_vir.COFF, nav_scaling_factors_vir.LOFF,
    //                                          nav_scaling_factors_vir.CFAC, nav_scaling_factors_vir.LFAC, &templat, &templon) == 0)
    //            {
    //                lat[i_image] = templat;
    //                lon[i_image] = templon;
    //            }
    //            else
    //            {
    //                lat[i_image] = FILL_VALUE_F;
    //                lon[i_image] = FILL_VALUE_F;

    //            }
    //        }
    //    }


    for (int y = 0; y < 3712; ++y)
    {
        for (int x = 0; x < 3712; ++x)
        {
            i_image = y * 3712 + x;

            snu_line_column_to_lat_lon(y, x, &lat[i_image], &lon[i_image], lon0, &nav_scaling_factors_vir);
        }
    }


}

QImage *SegmentListGeostationary::CalculateBitMap(bool HRV)
{
    // bitmap created for inverse infrared images
    if(HRV)
        imageptrs->ptrimagebitmap = new QImage(11136, 11136, QImage::Format_ARGB32);
    else
        imageptrs->ptrimagebitmap = new QImage(imageptrs->ptrimageGeostationary->width(), imageptrs->ptrimageGeostationary->height(), QImage::Format_ARGB32);

    QPainter painter(imageptrs->ptrimagebitmap);

    //    painter.translate(imageptrs->ptrimageGeostationary->width()/2, imageptrs->ptrimageGeostationary->height()/2);

    //    int diameter = (m_GeoSatellite != eGeoSatellite::H9 ? 3630 : 5445); // 3615;
    //    painter.setPen(Qt::NoPen);
    //    painter.setBrush(Qt::red);
    //    painter.drawEllipse(QRect(-diameter / 2, -diameter / 2, diameter, diameter));

    //    diameter = (m_GeoSatellite != eGeoSatellite::H9 ? 3600 : 5400); // 3615;
    //    //painter.setPen(QPen(QColor(1,1,1)));
    //    painter.setBrush(QColor(1,1,1));
    //    painter.drawEllipse(QRect(-diameter / 2, -diameter / 2, diameter, diameter));

    QPoint center;
    if(HRV)
    {
        center.setX(opts.geosatellites.at(geoindex).coffhrv);
        center.setY(opts.geosatellites.at(geoindex).loffhrv);
    }
    else
    {
        center.setX(opts.geosatellites.at(geoindex).coff);
        center.setY(opts.geosatellites.at(geoindex).loff);
    }

    painter.setPen(Qt::NoPen);
    painter.setBrush(QColor(1,1,1));

    if(m_GeoSatellite == eGeoSatellite::H9)
        painter.drawEllipse(center, opts.geosatellites.at(geoindex).coff - 26,
                            opts.geosatellites.at(geoindex).loff - 38);
    else
    {
        if(HRV)
            painter.drawEllipse(center, 5500 - 3, 5500);
        else
            painter.drawEllipse(center, 1804 - 3, 1804);
    }


    return(imageptrs->ptrimagebitmap);
}

// Error handling macro
#define NC_CHECK(func) \
    do { \
        int status = (func); \
        if (status != NC_NOERR) { \
            std::cerr << "NetCDF Error: " << nc_strerror(status) << std::endl; \
            return status; \
        } \
    } while(0)

// Complete direct HDF5 chunk reading with decompression
int SegmentListGeostationary::read_compressed_chunks_hdf5(const char* filename, const char* dataset_path,
                                void* data, const size_t* dims, int ndims,
                                int bits_per_sample, int components)
{
    herr_t status;

    // Open HDF5 file
    hid_t file_id = H5Fopen(filename, H5F_ACC_RDONLY, H5P_DEFAULT);
    if (file_id < 0) {
        std::cerr << "Failed to open HDF5 file" << std::endl;
        return -1;
    }

    // Open dataset
    hid_t dataset_id = H5Dopen2(file_id, dataset_path, H5P_DEFAULT);
    if (dataset_id < 0) {
        std::cerr << "Failed to open dataset: " << dataset_path << std::endl;
        H5Fclose(file_id);
        return -1;
    }

    // Get dataset creation property list
    hid_t dcpl_id = H5Dget_create_plist(dataset_id);
    if (dcpl_id < 0) {
        std::cerr << "Failed to get creation property list" << std::endl;
        H5Dclose(dataset_id);
        H5Fclose(file_id);
        return -1;
    }

    // Check if dataset is chunked
    H5D_layout_t layout = H5Pget_layout(dcpl_id);
    if (layout != H5D_CHUNKED) {
        std::cerr << "Dataset is not chunked" << std::endl;
        H5Pclose(dcpl_id);
        H5Dclose(dataset_id);
        H5Fclose(file_id);
        return -1;
    }

    // Get chunk dimensions
    std::vector<hsize_t> chunk_dims(ndims);
    status = H5Pget_chunk(dcpl_id, ndims, chunk_dims.data());
    if (status < 0) {
        std::cerr << "Failed to get chunk dimensions" << std::endl;
        H5Pclose(dcpl_id);
        H5Dclose(dataset_id);
        H5Fclose(file_id);
        return -1;
    }


    // Get datatype and element size
    hid_t dtype_id = H5Dget_type(dataset_id);
    size_t element_size = H5Tget_size(dtype_id);


    // Calculate chunk size in bytes
    size_t chunk_elements = 1;
    for (int i = 0; i < ndims; i++) {
        chunk_elements *= chunk_dims[i];
    }
    size_t uncompressed_chunk_size = chunk_elements * element_size;

    // Calculate number of chunks
    std::vector<hsize_t> num_chunks(ndims);
    hsize_t total_chunks = 1;
    for (int i = 0; i < ndims; i++) {
        num_chunks[i] = (dims[i] + chunk_dims[i] - 1) / chunk_dims[i];
        total_chunks *= num_chunks[i];
    }


    // Allocate buffers
    std::vector<uint8_t> compressed_buffer(uncompressed_chunk_size * 2);
    std::vector<uint8_t> decompressed_buffer(uncompressed_chunk_size);

    // Iterate through all chunks
    std::vector<hsize_t> chunk_offset(ndims, 0);

    for (hsize_t chunk_idx = 0; chunk_idx < total_chunks; chunk_idx++) {
        // Calculate chunk offset in dataset coordinates
        std::vector<hsize_t> offset(ndims);
        hsize_t temp = chunk_idx;
        for (int i = ndims - 1; i >= 0; i--) {
            offset[i] = (temp % num_chunks[i]) * chunk_dims[i];
            temp /= num_chunks[i];
        }


        // Read compressed chunk directly
        uint32_t filter_mask = 0;
        status = readRawChunk(dataset_id, offset.data(), &filter_mask,
                              compressed_buffer.data(), compressed_buffer.size());

        if (status < 0) {
            std::cerr << "Failed to read chunk " << chunk_idx << std::endl;
            continue;
        }

        // Check if chunk was filtered (compressed)
        if (filter_mask == 0) {

            // The compressed data doesn't include the size explicitly
            // We need to parse the CharLS header or use a known size

            // For simplicity, assume the entire buffer contains the compressed data
            // In practice, H5Dread_chunk doesn't tell us the compressed size directly
            // You might need to get this from the chunk index or file structure

            // Attempt decompression
            int width = chunk_dims[ndims - 1];
            int height = (ndims >= 2) ? chunk_dims[ndims - 2] : 1;

            // Decompress using CharLS
            charls::jpegls_decoder decoder;

            timer_charls.restart();

            try {
                decoder.source(compressed_buffer.data(), compressed_buffer.size());
                decoder.read_header();

                size_t decoded_size = decoder.get_destination_size();

                if (decoded_size != uncompressed_chunk_size) {
                    std::cerr << "Size mismatch: expected " << uncompressed_chunk_size
                              << ", got " << decoded_size << std::endl;
                }

                decoder.decode(decompressed_buffer.data(), uncompressed_chunk_size);


            } catch (const std::exception& e) {
                std::cerr << "Decompression failed: " << e.what() << std::endl;
                continue;
            }

            elapsed_charls += timer_charls.restart();

        } else {
            // Data is already uncompressed
            memcpy(decompressed_buffer.data(), compressed_buffer.data(),
                   uncompressed_chunk_size);
        }

        // Copy decompressed chunk to output array
        // Calculate destination position in output array
        std::vector<size_t> start_pos(ndims);
        std::vector<size_t> count(ndims);

        for (int i = 0; i < ndims; i++) {
            start_pos[i] = offset[i];
            count[i] = std::min((size_t)chunk_dims[i], dims[i] - start_pos[i]);

        }

        // Copy data element by element (handling partial chunks at boundaries)
        // This is a simplified version - for better performance, use memcpy for contiguous regions

        uint8_t* dest = static_cast<uint8_t*>(data);
        uint8_t* src = decompressed_buffer.data();

        // For a 2D case (most common)
        if (ndims == 2) {
            if(total_chunks == 1)
                memcpy(dest, src, count[0] *count[1] * element_size);
            else
            {
                for (size_t y = 0; y < count[0]; y++) {
                    for (size_t x = 0; x < count[1]; x++) {
                        size_t src_idx = (y * chunk_dims[1] + x) * element_size;
                        size_t dest_idx = ((start_pos[0] + y) * dims[1] +
                                           (start_pos[1] + x)) * element_size;
                        memcpy(dest + dest_idx, src + src_idx, element_size);
                    }
                }
            }
        } else {
            std::vector<size_t> indices(ndims, 0);
            bool done = false;

            while (!done) {
                // Calculate source and destination offsets
                size_t src_offset = 0;
                size_t dest_offset = 0;
                size_t src_stride = 1;
                size_t dest_stride = 1;

                for (int i = ndims - 1; i >= 0; i--) {
                    src_offset += indices[i] * src_stride;
                    dest_offset += (start_pos[i] + indices[i]) * dest_stride;
                    src_stride *= chunk_dims[i];
                    dest_stride *= dims[i];
                }

                memcpy(dest + dest_offset * element_size,
                       src + src_offset * element_size,
                       element_size);

                // Increment indices
                for (int i = ndims - 1; i >= 0; i--) {
                    indices[i]++;
                    if (indices[i] < count[i]) {
                        break;
                    }
                    indices[i] = 0;
                    if (i == 0) {
                        done = true;
                    }
                }
            }
        }

    }

    // Cleanup
    H5Tclose(dtype_id);
    H5Pclose(dcpl_id);
    H5Dclose(dataset_id);
    H5Fclose(file_id);

    return 0;
}

int SegmentListGeostationary::read_charls_compressed_ushort(const char* filename, const char* dataset_path,int ncid, int varid, uint16_t* data16)
{
    // Get variable dimensions
    int ndims, dimids[NC_MAX_VAR_DIMS];
    int retval;
    nc_type var_type;

    NC_CHECK(nc_inq_var(ncid, varid, nullptr, &var_type, &ndims, dimids, nullptr));


    size_t dims[NC_MAX_VAR_DIMS];
    size_t total_size = 1;

    for (int i = 0; i < ndims; i++) {
        NC_CHECK(nc_inq_dimlen(ncid, dimids[i], &dims[i]));
        total_size *= dims[i];
    }

    // Allocate buffer based on variable type
    size_t element_size;
    switch (var_type) {
    case NC_SHORT:  element_size = sizeof(short);          break;
    case NC_INT:    element_size = sizeof(int);            break;
    case NC_FLOAT:  element_size = sizeof(float);          break;
    case NC_DOUBLE: element_size = sizeof(double);         break;
    case NC_USHORT: element_size = sizeof(unsigned short); break;
    case NC_UINT:   element_size = sizeof(unsigned int);   break;
    default:
        std::cerr << "Unsupported data type" << std::endl;
        nc_close(ncid);
        return 1;
    }
    (void)element_size;   // validated above; the read below works in bytes
    uint8_t* data8 = reinterpret_cast<uint8_t*>(data16);
    NC_CHECK(read_charls_compressed(filename, dataset_path, ncid, varid, data8));
    data16 = reinterpret_cast<uint16_t*>(data8);
    return NC_NOERR;
}

int SegmentListGeostationary::read_charls_compressed(const char* filename, const char* dataset_path,int ncid, int varid, uint8_t* data8)
{
    // Check if variable has FCIDECOMP filter
    unsigned int filter_id;
    size_t nparams;
    unsigned int params[32];


    int has_filter = nc_inq_var_filter(ncid, varid, &filter_id, &nparams, params);
    int bits_per_sample = (nparams > 1) ? params[1] : 16;
    //int width = (nparams > 2) ? params[2] : dims[ndims-1];
    //int height = (nparams > 3) ? params[3] : dims[ndims-2];
    int components = (nparams > 4) ? params[4] : 1;


    if (has_filter == NC_NOERR && filter_id == 32018) {
        // Try direct read first (NetCDF should handle decompression automatically)
        int status = nc_get_var(ncid, varid, data8);

        if (status != NC_NOERR) {

            // Get variable dimensions
            int ndims, dimids[NC_MAX_VAR_DIMS];
            nc_type var_type;

            status = nc_inq_var(ncid, varid, nullptr, &var_type, &ndims, dimids, nullptr);
            if(status == NC_NOERR)
            {
                size_t dims[NC_MAX_VAR_DIMS];
                size_t total_size = 1;

                for (int i = 0; i < ndims; i++) {
                    nc_inq_dimlen(ncid, dimids[i], &dims[i]);
                    total_size *= dims[i];
                }

                NC_CHECK(read_compressed_chunks_hdf5(filename, dataset_path, data8, dims, ndims, bits_per_sample, components));
            }
            return status;
        }
        else {
            std::cout << "Using the plugin" << std::endl;
        }
    }
    else {
        // No filter, read normally
        return nc_get_var(ncid, varid, data8);
    }


    return NC_NOERR;
}

/*
 * Sun-normalise and Rayleigh-correct every solar band of an FCI recipe.
 *
 * Runs once over the full disc, in place, between reading the netCDF segments
 * and combining bands into R/G/B. Per-pixel geometry is computed and discarded
 * rather than stored: six full-disc float arrays would cost about 3 GB at
 * 11136 x 11136, on top of the ~3.5 GB the compose path already peaks at.
 *
 * See docs/superpowers/specs/2026-07-25-fci-rayleigh-correction-design.md
 */
/**
 * Mid-acquisition time of one FCI segment, from the OPE_<start>_<end> fields of
 * its filename. Invalid if they cannot be read.
 */
static QDateTime fciSegmentMidTime(const QString &fname)
{
    const int k = fname.indexOf("_OPE_");
    if (k < 0)
        return QDateTime();

    QDateTime t0 = QDateTime::fromString(fname.mid(k + 5, 14), "yyyyMMddhhmmss");
    QDateTime t1 = QDateTime::fromString(fname.mid(k + 20, 14), "yyyyMMddhhmmss");
    if (!t0.isValid() || !t1.isValid())
        return QDateTime();

    t0.setTimeZone(QTimeZone::UTC);
    t1.setTimeZone(QTimeZone::UTC);
    return t0.addMSecs(t0.msecsTo(t1) / 2);
}

void SegmentListGeostationary::applyFCISolarCorrection(QVector<float*> &bandBuf,
                                                       const QList<int> &bandIndices,
                                                       int outRes,
                                                       const QVector<double> &rowJd,
                                                       float *outFade,
                                                       quint8 *outWater)
{
    // Which slots in bandBuf hold solar bands? IR bands get neither
    // sun-normalisation nor a Rayleigh correction.
    QList<int> solarSlots;
    QList<int> solarBands;
    for (int bi = 0; bi < bandIndices.size(); ++bi) {
        const int bandIndex = bandIndices.at(bi);
        if (bandIndex >= 0 && bandIndex < RayleighCorrector::SolarBandCount) {
            solarSlots.append(bi);
            solarBands.append(bandIndex);
        }
    }

    if (solarSlots.isEmpty())
        return;   // IR-only recipe

    // Longest-wavelength solar band in this recipe drives the water test. Band
    // indices run blue to infrared, so that is simply the largest. Bands below
    // MinWaterTestLambda cannot separate water from dark vegetation, and rather
    // than guess we fall back to a black lower boundary everywhere - which is
    // what the correction did before the sea surface was modelled at all.
    int maskSlot = -1, maskBand = -1;
    for (int k = 0; k < solarSlots.size(); ++k) {
        if (solarBands.at(k) > maskBand) {
            maskBand = solarBands.at(k);
            maskSlot = solarSlots.at(k);
        }
    }
    const bool useOcean =
        RayleighCorrector::opticalDepthFCI(maskBand) > 0.0 &&
        RayleighCorrector::opticalDepthAt(RayleighCorrector::MinWaterTestLambda)
            >= RayleighCorrector::opticalDepthFCI(maskBand);

    if (!useOcean)
        qWarning() << "FCI Rayleigh: longest solar band in this recipe is too blue"
                   << "to separate water from land; sea surface not modelled";

    // Geography decides land from sea; brightness is then left with only the
    // question it is good at, whether cloud is sitting on the sea. Without a
    // shoreline file we fall back to brightness alone, which cannot tell dark
    // vegetation from ocean.
    QString gshhsFile;
    const bool haveGeoMask = loadShorelineMask(&gshhsFile);
    if (!haveGeoMask)
        qWarning() << "FCI Rayleigh: no shoreline mask at" << gshhsFile
                   << "- falling back to the brightness test, which reads dark"
                   << "vegetation at high view angle as water";

    // Sampling of the output grid, in km, which is what selects the FCI grid
    // definition. Geolocation comes from that definition rather than from the
    // INI's COFF/CFAC: those describe an MSG-shaped grid on the MSG ellipsoid,
    // and driving FCI from them lands two to four kilometres out - which put
    // the shoreline mask a few pixels off every coast. pixcoord2geocoordFCI is
    // the same transform the MET_12 coastline overlay is drawn with, so the
    // mask and the drawn coast now agree by construction.
    const double ssd = (outRes == 11136) ? 1.0 : 2.0;

    QDateTime dt = QDateTime::fromString(filedatestring, "yyyyMMddhhmm");
    if (!dt.isValid()) {
        qWarning() << "FCI Rayleigh: cannot parse filedatestring" << filedatestring
                   << "- skipping correction";
        return;
    }
    // fromString yields a local-time QDateTime; setTimeZone reinterprets the
    // same wall-clock fields as UTC, which is what the slot name means.
    dt.setTimeZone(QTimeZone::UTC);

    // Nominal slot time, used as mid-scan for the whole disc.
    const double jtime = dt.toMSecsSinceEpoch() / 86400000.0 + 2440587.5;

    // Nominal geostationary satellite position in ECEF (km). FCI segments carry
    // no orbit polynomials; station-keeping holds MTG-I1 within about 0.1 deg.
    const double subLon = opts.geosatellites.at(geoindex).longitude;
    const double satX   = SAT_HEIGHT * cos(subLon * D2R);
    const double satY   = SAT_HEIGHT * sin(subLon * D2R);
    const double satZ   = 0.0;

    // FCI takes about ten minutes to sweep the disc south to north, so a single
    // slot time is wrong by up to that much at the northern edge - roughly 2.4
    // degrees of solar hour angle. Near the terminator, where rho changes fast
    // with sza, that is enough to over- or under-remove by more than the whole
    // blue signal. Worse, it is one-signed: the modelled sun always lags, so a
    // sunrise terminator is under-corrected and a sunset one over-corrected,
    // which is why evening twilight came out red while morning did not.
    double jtimeFallback = jtime;
    int validRows = 0;
    double jdSum = 0.0;
    for (int i = 0; i < rowJd.size(); ++i)
        if (rowJd.at(i) > 0.0) { jdSum += rowJd.at(i); ++validRows; }
    if (validRows > 0)
        jtimeFallback = jdSum / validRows;
    else
        qWarning() << "FCI Rayleigh: no per-segment acquisition times;"
                   << "falling back to the nominal slot time for the whole disc";

    qDebug() << "FCI Rayleigh: res" << outRes << "jtime" << jtime
             << "subLon" << subLon << "solar bands" << solarSlots.size();

    QVector<int> lines(outRes);
    for (int i = 0; i < outRes; ++i)
        lines[i] = i;

    QAtomicInt rowsDone(0);

    QtConcurrent::blockingMap(lines, [&](int line) {
        pixgeoConversion pixconv;

        // Sun position for when this row was actually scanned, not for the slot.
        const double jrow = (line < rowJd.size() && rowJd.at(line) > 0.0)
                          ? rowJd.at(line) : jtimeFallback;
        struct snu_solar_epoch epoch;
        snu_solar_epoch_init(jrow, &epoch);

        // The compose buffer counts rows the way the files do - row 1 at the
        // south limb - because the reader places each segment straight from
        // start_position_row. So the FCI grid row is just the buffer row plus
        // one, and no flip is involved.
        const int grid_row = line + 1;

        for (int pixelx = 0; pixelx < outRes; ++pixelx) {
            double lat_deg = 0.0;
            double lon_deg = 0.0;

            if (pixconv.pixcoord2geocoordFCI(subLon, pixelx + 1, grid_row,
                                             &lat_deg, &lon_deg, ssd) != 0)
                continue;   // off-disc, stays FILL_VALUE_F

            const long i_pix = (long)line * outRes + pixelx;

            double mu0 = 0.0, theta0 = 0.0, phi0 = 0.0;
            snu_solar_params_at(&epoch, jrow, lat_deg * D2R, lon_deg * D2R,
                                &mu0, &theta0, &phi0);

            const float szaDeg = (float)(theta0 * R2D);
            const float saaDeg = (float)(phi0 * R2D);

            float vzaDeg = 0.0f;
            float vaaDeg = 0.0f;
            snu_vza_and_vaa(lat_deg, lon_deg, 0.0, satX, satY, satZ,
                            &vzaDeg, &vaaDeg);

            // Relative azimuth folded into [0, 180]; the phase function is even
            // in it, so the MSG path's matching 180 deg offsets would cancel.
            float raaDeg = fmodf(saaDeg - vaaDeg, 360.0f);
            if (raaDeg < 0.0f)
                raaDeg += 360.0f;
            if (raaDeg > 180.0f)
                raaDeg = 360.0f - raaDeg;

            // Both of these freeze at SzaLimit, so past the terminator the
            // amplification and the path reflectance keep describing the same
            // sun and their difference stays meaningful.
            const float f = RayleighCorrector::sunZenithFactor(szaDeg);
            // pathReflectance now works in TOA units with a spherical solar
            // path, so it stays in step with the frozen amplification by
            // construction and keeps falling past the terminator the way the
            // real illumination does. twilightFade remains as a backstop,
            // carrying the image to black over SzaLimit..SzaMax.
            const float w = RayleighCorrector::twilightFade(szaDeg);

            // Decide how watery the pixel is before correcting anything, from
            // the longest solar band against a black lower boundary. Water is
            // far darker than land toward the red, and this is the term that
            // decides whether the sea surface reflects sky into the view.
            // Hand the geometry on to any layered composite that follows, so it
            // does not have to be derived twice.
            const bool geoWater = haveGeoMask && LandSeaMask::isWater(lat_deg, lon_deg);
            if (outFade)  outFade[i_pix]  = w;
            if (outWater) outWater[i_pix] = geoWater ? 1 : 0;

            float water = 0.0f;
            if (useOcean && w > 0.0f && bandBuf[maskSlot][i_pix] != FILL_VALUE_F
                && (!haveGeoMask || geoWater)) {
                const float mb = RayleighCorrector::surfaceReflectance(
                    maskBand, szaDeg, vzaDeg,
                    bandBuf[maskSlot][i_pix] * f
                        - RayleighCorrector::pathReflectance(
                              maskBand, szaDeg, vzaDeg, raaDeg));
                water = haveGeoMask ? RayleighCorrector::cloudFreeFraction(mb)
                                    : RayleighCorrector::waterFraction(mb);
            }

            for (int k = 0; k < solarSlots.size(); ++k) {
                float *buf = bandBuf[solarSlots.at(k)];

                if (buf[i_pix] == FILL_VALUE_F)
                    continue;

                if (w == 0.0f) {
                    buf[i_pix] = 0.0f;   // night
                    continue;
                }

                const float brf = buf[i_pix] * f;
                const float rho = RayleighCorrector::pathReflectance(
                    solarBands.at(k), szaDeg, vzaDeg, raaDeg, water);

                // Taking the path term off leaves the surface seen through the
                // atmosphere, not the surface. Undo the two-way transmittance
                // and the ground-to-sky bouncing to get there.
                buf[i_pix] = w * RayleighCorrector::surfaceReflectance(
                    solarBands.at(k), szaDeg, vzaDeg, brf - rho);
            }
        }

        const int done = rowsDone.fetchAndAddOrdered(1) + 1;
        if ((done & 0x1FF) == 0)
            emit progressCounter(70 + (8 * done) / outRes);
    });
}

namespace {

/** A full-globe equirectangular image, kept as 8-bit luminance. */
struct GlobeLuminance
{
    QVector<quint8> lum;
    int w = 0, h = 0;

    bool valid() const { return w > 0 && h > 0 && lum.size() == (qsizetype)w * h; }

    /**
     * Bilinear sample, 0..1. Longitude wraps, latitude clamps.
     *
     * Interpolated rather than nearest because a lights image is typically
     * coarser than the FCI grid - a 8192-wide Black Marble is about 5 km at the
     * equator against 1 km for vis_06 - and nearest-neighbour would turn every
     * city into a visible rectangle.
     */
    float sample(double latDeg, double lonDeg) const
    {
        if (!valid())
            return 0.0f;

        const double fx = (lonDeg + 180.0) / 360.0 * (double)w - 0.5;
        const double fy = (90.0 - latDeg) / 180.0 * (double)h - 0.5;

        const int x0 = (int)std::floor(fx);
        const int y0 = (int)std::floor(fy);
        const double tx = fx - (double)x0;
        const double ty = fy - (double)y0;

        auto wrapX  = [this](int x) { x %= w; return x < 0 ? x + w : x; };
        auto clampY = [this](int y) { return y < 0 ? 0 : (y >= h ? h - 1 : y); };

        const int xa = wrapX(x0), xb = wrapX(x0 + 1);
        const int ya = clampY(y0), yb = clampY(y0 + 1);

        const double v00 = lum.at((qsizetype)ya * w + xa);
        const double v10 = lum.at((qsizetype)ya * w + xb);
        const double v01 = lum.at((qsizetype)yb * w + xa);
        const double v11 = lum.at((qsizetype)yb * w + xb);

        const double top = v00 + tx * (v10 - v00);
        const double bot = v01 + tx * (v11 - v01);
        return (float)((top + ty * (bot - top)) / 255.0);
    }
};

GlobeLuminance loadGlobeLuminance(const QString &path)
{
    GlobeLuminance g;
    if (path.isEmpty())
        return g;

    QImage src(path);
    if (src.isNull()) {
        qWarning() << "FCI GeoColor: cannot read the city-lights image at" << path
                   << "- the night side will be unlit";
        return g;
    }

    const QImage grey = src.convertToFormat(QImage::Format_Grayscale8);
    g.w = grey.width();
    g.h = grey.height();
    g.lum.resize((qsizetype)g.w * g.h);
    for (int y = 0; y < g.h; ++y)
        memcpy(g.lum.data() + (qsizetype)y * g.w, grey.constScanLine(y), (size_t)g.w);

    if (g.w != 2 * g.h)
        qWarning() << "FCI GeoColor: city-lights image is" << g.w << "x" << g.h
                   << "- a full-globe equirectangular image should be 2:1,"
                   << "so this one will be sampled in the wrong place";
    else
        qDebug() << "FCI GeoColor: city lights" << g.w << "x" << g.h << "from" << path;

    return g;
}

/** Range-clip and gamma, the same mapping the additive recipes use. */
inline float stretchDisplay(float v, float from, float to, float gamma)
{
    if (v < from) v = from;
    if (v > to)   v = to;

    const float norm = (to != from) ? (v - from) / (to - from) : 0.0f;
    return (gamma == 1.0f) ? norm : std::pow(norm, 1.0f / gamma);
}

} // namespace

void SegmentListGeostationary::composeFCIGeoColor(const QVector<float*> &bandBuf,
                                                  const QStringList &uniqueBands,
                                                  int outRes,
                                                  const RGBRecipe &rec,
                                                  const float *fade,
                                                  const quint8 *water)
{
    const int iRed = uniqueBands.indexOf(rec.Colorvector.at(0).channels.at(0));
    const int iGrn = uniqueBands.indexOf(rec.Colorvector.at(1).channels.at(0));
    const int iBlu = uniqueBands.indexOf(rec.Colorvector.at(2).channels.at(0));

    if (iRed < 0 || iGrn < 0 || iBlu < 0) {
        qWarning() << "FCI GeoColor: a day band is missing - nothing to compose";
        return;
    }

    // The rest are dependencies. Each one missing costs a layer, not the image.
    const int iNir = uniqueBands.indexOf("vis_08");
    const int i38  = uniqueBands.indexOf("ir_38");
    const int i105 = uniqueBands.indexOf("ir_105");

    const bool haveNdvi  = (iNir >= 0);
    const bool haveNight = (i38 >= 0 && i105 >= 0);

    if (!haveNdvi)
        qWarning() << "FCI GeoColor: no vis_08 - vegetation enhancement is off";
    if (!haveNight)
        qWarning() << "FCI GeoColor: no ir_38/ir_105 - the night side will be"
                   << "bare ground with no cloud";

    const float *bR   = bandBuf.at(iRed);
    const float *bG   = bandBuf.at(iGrn);
    const float *bB   = bandBuf.at(iBlu);
    const float *bNir = haveNdvi  ? bandBuf.at(iNir) : nullptr;
    const float *b38  = haveNight ? bandBuf.at(i38)  : nullptr;
    const float *b105 = haveNight ? bandBuf.at(i105) : nullptr;

    const RGBRecipeColor &cR = rec.Colorvector.at(0);
    const RGBRecipeColor &cG = rec.Colorvector.at(1);
    const RGBRecipeColor &cB = rec.Colorvector.at(2);

    // One gamma drives the terminator, because the night weight is a single
    // number per pixel. Three different day gammas would need three, and the
    // recipe has no reason to want them.
    if (cR.gamma != cG.gamma || cR.gamma != cB.gamma)
        qWarning() << "FCI GeoColor: the three day gammas differ"
                   << cR.gamma << cG.gamma << cB.gamma
                   << "- the terminator blend will use the red one, so green and"
                   << "blue may tint slightly across it";
    const float dayGamma = cR.gamma;

    const GlobeLuminance lights = loadGlobeLuminance(opts.fcinightlights);
    if (!lights.valid() && !opts.fcinightlights.isEmpty())
        qWarning() << "FCI GeoColor: night side will be unlit";

    // Geolocation is only needed to place the lights, so it is only paid for
    // when there are lights to place.
    const bool needGeo = lights.valid();

    const double subLon = opts.geosatellites.at(geoindex).longitude;

    // GeoColor always composes on the visible grid, so the sampling is 1 km.
    // Same FCI grid definition the mask and the coastline overlay use.
    const double ssd = 1.0;

    QVector<int> lines(outRes);
    for (int i = 0; i < outRes; ++i)
        lines[i] = i;

    QAtomicInt rowsDone(0);

    // Take the base pointer once. QImage::scanLine is non-const and runs
    // detach(), which bumps a plain non-atomic counter - harmless from one
    // thread, a data race from many. Rows never overlap, so indexing the buffer
    // directly is both safe and one call cheaper per row.
    uchar *const imgBits = imageptrs->ptrimageGeostationary->bits();
    const qsizetype imgStride = imageptrs->ptrimageGeostationary->bytesPerLine();

    QtConcurrent::blockingMap(lines, [&](int line) {
        pixgeoConversion pixconv;

        // The compose buffer is south-up; the image is stored display-up.
        const int display_row = outRes - 1 - line;
        QRgb *row_col = (QRgb *)(imgBits + (qsizetype)display_row * imgStride);

        for (int pixelx = 0; pixelx < outRes; ++pixelx) {
            const long i_pix = (long)line * outRes + pixelx;

            // What counts as being on the disc. The infrared window is the only
            // band that means anything at every hour, so where it exists it
            // decides. Letting a visible band decide instead punched the night
            // side full of holes: it carries no signal there, so any pixel it
            // failed to report took the whole composite with it.
            const bool onDisc = haveNight
                ? (b105[i_pix] != FILL_VALUE_F)
                : (bR[i_pix] != FILL_VALUE_F && bG[i_pix] != FILL_VALUE_F
                                             && bB[i_pix] != FILL_VALUE_F);

            if (!onDisc) {
                row_col[pixelx] = qRgb(0, 0, 0);
                continue;
            }

            // A missing visible band is darkness, not absence. Past the
            // terminator that is exactly right, and on the day side the
            // night weight is zero, so such a pixel comes out black either way.
            const float r = (bR[i_pix] != FILL_VALUE_F) ? bR[i_pix] : 0.0f;
            const float g = (bG[i_pix] != FILL_VALUE_F) ? bG[i_pix] : 0.0f;
            const float b = (bB[i_pix] != FILL_VALUE_F) ? bB[i_pix] : 0.0f;

            const bool isWater = (water[i_pix] != 0);

            // ---- day ----------------------------------------------------
            // NDVI from the corrected reflectances. Both bands carry the same
            // twilight fade and a ratio cancels it, so the index stays valid
            // right through the terminator even as the signal dies away.
            GeoColorRGB day = { r, g, b };
            if (haveNdvi && !isWater) {
                const float nir = bNir[i_pix];
                if (nir != FILL_VALUE_F) {
                    const float den = nir + r;
                    if (den > 1.0e-4f) {
                        const float veg =
                            GeoColor::vegetationFraction((nir - r) / den);
                        if (veg > 0.0f)
                            day = GeoColor::greenVegetation(day, nir, veg);
                    }
                }
            }

            const GeoColorRGB dayDisp = {
                stretchDisplay(day.r, cR.rangefrom, cR.rangeto, cR.gamma),
                stretchDisplay(day.g, cG.rangefrom, cG.rangeto, cG.gamma),
                stretchDisplay(day.b, cB.rangefrom, cB.rangeto, cB.gamma)
            };

            // ---- night --------------------------------------------------
            GeoColorRGB night = GeoColor::nightBase(isWater);

            if (needGeo) {
                double lat_deg = 0.0, lon_deg = 0.0;
                if (pixconv.pixcoord2geocoordFCI(subLon, pixelx + 1, line + 1,
                                                 &lat_deg, &lon_deg, ssd) == 0)
                    night = GeoColor::addCityLights(night,
                                                    lights.sample(lat_deg, lon_deg));
            }

            if (haveNight) {
                const float t105 = b105[i_pix];
                const float t38  = b38[i_pix];
                if (t105 != FILL_VALUE_F && t38 != FILL_VALUE_F)
                    night = GeoColor::nightClouds(night, t105, t38);
            }

            // ---- terminator ---------------------------------------------
            const GeoColorRGB out = GeoColor::blend(
                dayDisp, night, GeoColor::nightWeight(fade[i_pix], dayGamma));

            row_col[pixelx] = qRgb((int)(out.r * 255.0f + 0.5f),
                                   (int)(out.g * 255.0f + 0.5f),
                                   (int)(out.b * 255.0f + 0.5f));
        }

        const int done = rowsDone.fetchAndAddOrdered(1) + 1;
        if ((done & 0x1FF) == 0)
            emit progressCounter(78 + (20 * done) / outRes);
    });
}

// Native resolution of each FCI band, indexed by spectral channel number.
static const int FCI_ROWS[16] = {
    11136, 11136, 11136, 11136, 11136, 11136, 11136, 11136,
    5568, 5568, 5568, 5568, 5568, 5568, 5568, 5568
};
// Central wavenumbers (cm-1) for IR bands (index 8-15 → offset 0-7)
static const double FCI_NU[8] = {
    2631.6, 1587.3, 1369.9, 1149.4, 1030.9, 952.4, 813.0, 751.9
};
static const double FCI_C1 = 1.19104e-5;
static const double FCI_C2 = 1.43877;

/*
 * One band of one segment file, holding everything needed to read and place it
 * so that a worker never has to go near netCDF.
 */
struct FCIBandRead
{
    QString dataset;            // /data/<band>/measured/effective_radiance
    int     slot         = 0;   // which bandBuf entry this fills
    int     bandIndex    = 0;   // spectral channel number; >= 8 is infrared
    int     startRow     = 0;   // 1-based, as the file stores it
    int     startCol     = 0;
    int     nRows        = 0;
    int     nCols        = 0;
    int     nativeRes    = 0;
    float   scale        = 1.0f;
    float   offset       = 0.0f;
    quint16 fill         = 65535;
    float   solarIrr     = 1.0f;
    bool    skipFirstRow = false; // the segment below owns our first output row
    float*  sharedRow    = nullptr; // where to put it instead, for a serial merge
};

struct FCISegmentRead
{
    QString networkPath;
    QString fileName;
    QList<FCIBandRead> bands;
};

/*
 * Serialises every HDF5 call the concurrent read pass makes.
 *
 * libhdf5 may or may not have been built --enable-threadsafe, and on a build
 * that was not, concurrent calls corrupt its global state. Holding this over
 * the HDF5 calls makes the pass correct either way. It is never held across a
 * decode, which is where all the time goes.
 */
static QMutex fciReadMutex;

/*
 * Read every requested band of one FCI segment into the full-disc band buffers.
 *
 * The two-phase shape of this - raw chunk under the lock, decode outside it -
 * is the whole point. Reading through netCDF runs the JPEG-LS decode inside
 * HDF5, and a thread-safe libhdf5 wraps every entry point in one global mutex:
 * sixteen threads reading a disc that way burn 47 s of CPU to do 4.6 s of work
 * and finish no sooner than one thread does. H5Dread_chunk hands over the
 * chunk still compressed, which costs about 0.2 s for a whole disc under the
 * lock and leaves the decode in our own code, where threads actually run.
 * Measured over a 40-chunk disc and three visible bands: 6.0 s serial to 0.3 s
 * on sixteen threads, decoding bit-for-bit what the FCIDECOMP plugin decodes.
 */
static void readFCISegment(const FCISegmentRead &seg,
                           const QVector<float*> &bandBuf,
                           int outRes)
{
    const long totalPix = (long)outRes * outRes;

    // The copy is per worker rather than up front so that only as many copies
    // as there are threads exist at once, and so the copies overlap each other
    // instead of queueing the way one serial loop made them.
    QString filePath = seg.networkPath;
    QString localCopy;
    if (opts.copyMTGfiles) {
        localCopy = QDir::tempPath() + "/" + seg.fileName;
        QFile::remove(localCopy);
        if (!QFile::copy(seg.networkPath, localCopy)) {
            qWarning() << "Failed to copy MTG file:" << seg.networkPath;
            return;
        }
        filePath = localCopy;
    }

    const QByteArray baPath = filePath.toUtf8();

    hid_t fid;
    {
        QMutexLocker locker(&fciReadMutex);
        fid = H5Fopen(baPath.constData(), H5F_ACC_RDONLY, H5P_DEFAULT);
    }
    if (fid < 0) {
        qWarning() << "FCI: cannot open" << filePath;
        if (!localCopy.isEmpty()) QFile::remove(localCopy);
        return;
    }

    for (const FCIBandRead &b : seg.bands) {
        const QByteArray baDset = b.dataset.toLocal8Bit();

        QVector<quint8>  compressed;   // filled when the raw-chunk path applies
        QVector<quint16> dn;           // filled directly by the fallback
        int  stride   = b.nCols;       // row stride of whatever ends up in dn
        long dnCount  = 0;

        {
            QMutexLocker locker(&fciReadMutex);

            hid_t did = H5Dopen2(fid, baDset.constData(), H5P_DEFAULT);
            if (did < 0) {
                qWarning() << "FCI: no dataset" << b.dataset << "in" << seg.fileName;
                continue;
            }

            hid_t dcpl = H5Dget_create_plist(did);
            hsize_t chunkDims[2] = { 0, 0 };
            bool oneChunk = false;

            // bFciDecomp asks for the decode to be left to the FCIDECOMP HDF5
            // filter, as it did before this pass was made concurrent. That
            // serialises it, so it is the slow way round and only worth setting
            // to check the raw path against.
            if (!opts.bFciDecomp && dcpl >= 0 && H5Pget_layout(dcpl) == H5D_CHUNKED
                && H5Pget_chunk(dcpl, 2, chunkDims) == 2)
            {
                // FCI stores a segment as a single chunk, padded out past the
                // data - 300 x 11136 over 278 rows of measurement. Anything
                // else falls through to the filtered read below.
                oneChunk = ((int)chunkDims[0] >= b.nRows && (int)chunkDims[1] >= b.nCols);
            }

            if (oneChunk) {
                hsize_t offset[2] = { 0, 0 };
                hsize_t storage = 0;
                quint32 filterMask = 0;
                if (H5Dget_chunk_storage_size(did, offset, &storage) >= 0 && storage > 0) {
                    compressed.resize((int)storage);
                    if (readRawChunk(did, offset, &filterMask, compressed.data(),
                                     (size_t)compressed.size()) >= 0 && filterMask == 0) {
                        stride  = (int)chunkDims[1];
                        dnCount = (long)chunkDims[0] * chunkDims[1];
                    } else {
                        // Chunk stored unfiltered, or unreadable as a chunk.
                        compressed.clear();
                    }
                }
            }

            if (compressed.isEmpty()) {
                // Let HDF5 run the filter itself. Correct on any layout, and
                // serialised by the lock we are already holding.
                dn.resize(b.nRows * b.nCols);
                stride = b.nCols;
                if (H5Dread(did, H5T_NATIVE_USHORT, H5S_ALL, H5S_ALL,
                            H5P_DEFAULT, dn.data()) < 0) {
                    qWarning() << "FCI: cannot read" << b.dataset << "in" << seg.fileName;
                    dn.clear();
                }
            }

            if (dcpl >= 0) H5Pclose(dcpl);
            H5Dclose(did);
        }

        // ---- decode, outside the lock ------------------------------------
        if (!compressed.isEmpty()) {
            dn.resize((int)dnCount);
            try {
                charls::jpegls_decoder decoder;
                decoder.source(compressed.constData(), (size_t)compressed.size());
                decoder.read_header();
                decoder.decode(dn.data(), (size_t)dnCount * sizeof(quint16));
            } catch (const std::exception &e) {
                qWarning() << "FCI: JPEG-LS decode failed for" << b.dataset
                           << "in" << seg.fileName << ":" << e.what();
                continue;
            }
        }
        if (dn.isEmpty())
            continue;

        // ---- radiance to physical value, and place it --------------------
        const bool   isIR  = (b.bandIndex >= 8);
        const double nu    = isIR ? FCI_NU[b.bandIndex - 8] : 0.0;
        const double nu3   = nu * nu * nu;
        const float  sf    = b.scale;
        const float  ao    = b.offset;
        const quint16 fv   = b.fill;
        const float  solar = b.solarIrr;
        float* dest        = bandBuf.at(b.slot);

        // skipFirstRow is set only where two segments subsample onto the same
        // output row; see the ownership pass in ComposeGeoRGBRecipeMTGInThread.
        // That row goes to a scratch row of its own and is merged in afterwards,
        // so this segment never writes a pixel another thread might be writing.
        for (int row = 0; row < b.nRows; row++) {
            const bool deferRow = (row == 0 && b.skipFirstRow);
            if (deferRow && b.sharedRow == nullptr)
                continue;

            const int abs_row = b.startRow - 1 + row;
            const quint16* src = dn.constData() + (long)row * stride;

            for (int col = 0; col < b.nCols; col++) {
                const int abs_col = b.startCol - 1 + col;
                const quint16 raw = src[col];
                if (raw == fv) continue;

                const float L = (float)raw * sf + ao;

                float physVal;
                if (isIR) {
                    // The Planck inversion has nothing to say about a
                    // non-positive radiance.
                    if (L <= 0.0f) continue;
                    physVal = (float)(FCI_C2 * nu / log(1.0 + FCI_C1 * nu3 / (double)L));
                } else {
                    // FCI puts zero radiance at DN 204 in every band, so on
                    // the night side the visible channels sit right on that
                    // point with noise either side. Measured on a night
                    // segment, 11.6 % of valid pixels land below it.
                    //
                    // Discarding those treated a perfectly good measurement
                    // of a dark scene as missing data, and each one came out
                    // as an off-disc black pixel - the speckle over
                    // night-side cloud. A negative radiance here means zero
                    // plus noise; _FillValue above is what actually marks
                    // data that is not there.
                    physVal = (L > 0.0f)
                            ? (float)(M_PI * (double)L / (double)solar)
                            : 0.0f;
                }

                if (deferRow) {
                    // Only ever the subsample branch, so the output column is
                    // abs_col / 2, and the same first-wins gate applies.
                    const int oc = abs_col / 2;
                    if (oc >= 0 && oc < outRes && b.sharedRow[oc] == FILL_VALUE_F)
                        b.sharedRow[oc] = physVal;
                    continue;
                }

                if (b.nativeRes == outRes) {
                    const long i_out = (long)abs_row * outRes + abs_col;
                    if (i_out >= 0 && i_out < totalPix)
                        dest[i_out] = physVal;
                } else if (b.nativeRes > outRes) {
                    // VIS(11136) → output IR(5568): subsample 2:1
                    const long i_out = (long)(abs_row / 2) * outRes + abs_col / 2;
                    if (i_out >= 0 && i_out < totalPix && dest[i_out] == FILL_VALUE_F)
                        dest[i_out] = physVal;
                } else {
                    // IR(5568) → output VIS(11136): replicate into the 2x2
                    // block. Nearest-neighbour rather than interpolated,
                    // because a brightness temperature smeared across a
                    // cloud edge is a temperature nothing in the scene has,
                    // and the thresholds downstream would read it as a
                    // cloud type that is not there.
                    const int f = outRes / b.nativeRes;
                    for (int dy = 0; dy < f; dy++) {
                        const long out_row = (long)abs_row * f + dy;
                        if (out_row < 0 || out_row >= outRes) continue;
                        for (int dx = 0; dx < f; dx++) {
                            const long out_col = (long)abs_col * f + dx;
                            if (out_col < 0 || out_col >= outRes) continue;
                            dest[out_row * outRes + out_col] = physVal;
                        }
                    }
                }
            }
        }
    }

    {
        QMutexLocker locker(&fciReadMutex);
        H5Fclose(fid);
    }

    if (!localCopy.isEmpty())
        QFile::remove(localCopy);
}

/**
 * Read one channel out of one FCI chunk file.
 *
 * A chunk carries only the rows it scanned, so what comes back is the band of
 * the disc it covers, 1-based and inclusive in that channel's own grid, with
 * the calibration needed to turn its counts into radiance. Decoding takes the
 * same two paths the compose does : the FCIDECOMP plugin when HDF5 has it, and
 * the CharLS fallback when it does not.
 */
FciChunkRead SegmentListGeostationary::readFCIChunk(const QString &path, const QString &band)
{
    FciChunkRead out;

    QByteArray baPath = path.toUtf8();
    const char *cpath = baPath.constData();

    int ncid;
    if (nc_open(cpath, NC_NOWRITE, &ncid) != NC_NOERR) {
        qWarning() << "HRFI sharpen: cannot open" << path;
        return out;
    }

    const QString strmeasured = "/data/" + band + "/measured";
    QByteArray baMeas = strmeasured.toLocal8Bit();
    int grp;
    if (nc_inq_grp_full_ncid(ncid, baMeas.constData(), &grp) != NC_NOERR) {
        nc_close(ncid);
        return out;
    }

    int varid;
    if (nc_inq_varid(grp, "effective_radiance", &varid) != NC_NOERR) {
        nc_close(ncid);
        return out;
    }

    nc_get_att_float(grp, varid, "scale_factor", &out.scale);
    nc_get_att_float(grp, varid, "add_offset", &out.offset);
    nc_get_att_ushort(grp, varid, "_FillValue", &out.fill);

    ushort sr = 0, er = 0;
    int vid;
    bool posok =
        nc_inq_varid(grp, "start_position_row", &vid) == NC_NOERR &&
        nc_get_var_ushort(grp, vid, &sr) == NC_NOERR &&
        nc_inq_varid(grp, "end_position_row", &vid) == NC_NOERR &&
        nc_get_var_ushort(grp, vid, &er) == NC_NOERR;
    if (!posok || er < sr) {
        nc_close(ncid);
        return out;
    }

    // Size the buffer from the variable rather than from the row positions. The
    // two agree on a full disc, but the array is what is about to be written
    // into and a mismatch there is an overrun rather than a wrong picture.
    int ndims = 0, dimids[NC_MAX_VAR_DIMS];
    if (nc_inq_var(grp, varid, nullptr, nullptr, &ndims, dimids, nullptr) != NC_NOERR || ndims != 2) {
        nc_close(ncid);
        return out;
    }
    size_t dims[2] = { 0, 0 };
    nc_inq_dimlen(grp, dimids[0], &dims[0]);
    nc_inq_dimlen(grp, dimids[1], &dims[1]);
    if (dims[0] == 0 || dims[1] == 0) {
        nc_close(ncid);
        return out;
    }

    out.dn.resize((qsizetype)dims[0] * dims[1]);

    const QString strrad = strmeasured + "/effective_radiance";
    QByteArray baRad = strrad.toLocal8Bit();

    int rc;
    if (opts.bFciDecomp)
        rc = nc_get_var_ushort(grp, varid, out.dn.data());
    else
        rc = read_charls_compressed_ushort(cpath, baRad.constData(), grp, varid, out.dn.data());

    nc_close(ncid);

    if (rc != NC_NOERR) {
        qWarning() << "HRFI sharpen: cannot read" << band << "from" << path;
        out.dn.clear();
        return out;
    }

    out.startRow = sr;
    out.endRow   = er;
    out.rows     = (int)dims[0];
    out.cols     = (int)dims[1];
    return out;
}

/*
 * Sharpening a finished composite with the HRFI vis_06.
 *
 * vis_06_hr is vis_06 : the two carry the same central wavelength, the same
 * spectral width and - measured on the files - the same scale_factor,
 * add_offset and solar irradiance, differing only in sampling distance, 500 m
 * against 1000. So the ratio of the two is a pure resolution term with no
 * spectral mismatch behind it : nothing to unmix, no colour shift to correct,
 * and no strength to choose. Scale each colour of the composite by it and the
 * result is the composite it would have been on a finer grid, to the extent one
 * band can say so.
 *
 * The ratio is formed on radiance, and the image it multiplies is not radiance
 * but a gamma-encoded brightness - the compose writes outmax * norm^(1/gamma).
 * Scaling the reflectance by k therefore scales the drawn value by k^(1/gamma),
 * which is what displayGamma is for. Applying k raw to a gamma 2.2 image would
 * exaggerate every edge by more than a factor of two.
 */

// Radiance below which the denominator is noise rather than signal, in the
// mW.m-2.sr-1.(cm-1)-1 the files hold.
//
// FCI puts zero radiance at count 204 and quantises 3.39e-4 of reflectance per
// count. The night side is that zero plus a count or two of noise, and dividing
// by it gives an arbitrary ratio that would paint speckle across the unlit half
// of the disc. The darkest genuinely sunlit pixel of a real disc sits near 0.015
// reflectance, about 44 counts, and the gap between the two is wide enough that
// the threshold hardly matters as long as it is inside it : 0.1 is 14 counts,
// five times the night noise and a third of the darkest daylight.
static constexpr float SharpenMinRadiance = 0.1f;

// How far one 0.5 km sample is allowed to depart from the 1 km mean it sits in.
// Four contiguous samples averaging to their own mean cannot honestly differ
// from it by more than a factor of four, and in practice a coastline or a cloud
// edge is the extreme case. The clamp is there for the pixels just above the
// noise floor, where a small denominator can still throw a large ratio.
static constexpr float SharpenMinRatio = 0.25f;
static constexpr float SharpenMaxRatio = 4.0f;

void SegmentListGeostationary::maybeSharpenWithHRFI(const RGBRecipe &rec)
{
    if (!opts.bFciSharpenHRFI)
        return;

    if (hrfisegmentfilelist.isEmpty()) {
        qInfo() << "HRFI sharpen: asked for, but no HRFI chunks for this slot -"
                << "the image is the plain 1 km composite";
        return;
    }

    if (!fciRecipeIsSharpenable(rec)) {
        qInfo() << "HRFI sharpen: asked for, but" << rec.Name
                << "is not drawn on the 1 km solar grid - nothing to sharpen";
        return;
    }

    // Every colour of a solar recipe shares one gamma, so one number is enough.
    const float gamma = rec.Colorvector.isEmpty() ? 2.2f : rec.Colorvector.at(0).gamma;
    sharpenGeoImageWithHRFI(hrfiimagepath, hrfisegmentfilelist, gamma);
}

bool SegmentListGeostationary::sharpenGeoImageWithHRFI(const QString &hrfiDir,
                                                       const QStringList &hrfiFiles,
                                                       float displayGamma)
{
    QImage *current = imageptrs->ptrimageGeostationary;
    if (current == nullptr || current->isNull()) {
        qWarning() << "HRFI sharpen: no composed image";
        return false;
    }

    const int loRes = current->width();
    if (current->height() != loRes || loRes != 11136) {
        qWarning() << "HRFI sharpen: the composite is" << current->width() << "x"
                   << current->height() << "- only the 1 km FDHSI grid can be sharpened";
        return false;
    }
    const int hiRes = 2 * loRes;

    QElapsedTimer timer;
    timer.start();
    emit progressCounter(2);

    // The composite has to survive being replaced by its own sharpened version,
    // and at 11136 that copy is 496 MB against the 1.98 GB of the output.
    const QImage composite = current->copy();

    // ---- the denominator : FDHSI vis_06 on the grid the composite was drawn on
    //
    // Held as counts, indexed by image row so the composite and it are in the
    // same orientation and nothing has to be flipped per pixel later.
    QVector<quint16> lo((qsizetype)loRes * loRes, (quint16)65535);
    float loScale = 1.0f, loOffset = 0.0f;
    quint16 loFill = 65535;
    bool loCalRead = false;
    int loChunks = 0;

    for (const QString &fname : segmentfilelist) {
        if (!fname.contains("BODY"))
            continue;

        const FciChunkRead c = readFCIChunk(getImagePath() + "/" + fname, "vis_06");
        if (!c.isValid() || c.cols != loRes)
            continue;

        if (!loCalRead) {
            loScale = c.scale;
            loOffset = c.offset;
            loFill = c.fill;
            loCalRead = true;
        }

        for (int l = 0; l < c.rows; l++) {
            const int imgRow = loRes - (c.startRow + l);
            if (imgRow < 0 || imgRow >= loRes)
                continue;
            memcpy(lo.data() + (qsizetype)imgRow * loRes,
                   c.dn.constData() + (qsizetype)l * c.cols,
                   (size_t)loRes * sizeof(quint16));
        }
        loChunks++;
        emit progressCounter(2 + (28 * loChunks) / 40);
    }

    if (!loCalRead) {
        qWarning() << "HRFI sharpen: no FDHSI vis_06 to divide by";
        return false;
    }

    // ---- the output, written a chunk of the numerator at a time ------------
    imageptrs->InitializeImageGeostationary(hiRes, hiRes);
    QImage *out = imageptrs->ptrimageGeostationary;

    const float invGamma = (displayGamma > 0.0f) ? 1.0f / displayGamma : 1.0f;

    QAtomicInteger<qint64> nSharpened(0);
    QAtomicInteger<qint64> nFloored(0);
    QAtomicInteger<qint64> nClamped(0);

    int hiChunks = 0;
    for (const QString &fname : hrfiFiles) {
        if (!fname.contains("BODY"))
            continue;

        const FciChunkRead c = readFCIChunk(hrfiDir + "/" + fname, "vis_06_hr");
        if (!c.isValid() || c.cols != hiRes)
            continue;

        QVector<int> rowsOfChunk(c.rows);
        for (int l = 0; l < c.rows; l++)
            rowsOfChunk[l] = l;

        QtConcurrent::blockingMap(rowsOfChunk, [&](const int &l) {
            const int imgRow = hiRes - (c.startRow + l);
            if (imgRow < 0 || imgRow >= hiRes)
                return;

            const QRgb *srcRow = (const QRgb *)composite.constScanLine(imgRow / 2);
            const quint16 *loRow = lo.constData() + (qsizetype)(imgRow / 2) * loRes;
            const quint16 *hiRow = c.dn.constData() + (qsizetype)l * c.cols;
            QRgb *dstRow = (QRgb *)out->scanLine(imgRow);

            qint64 sharpened = 0, floored = 0, clamped = 0;

            for (int x = 0; x < hiRes; x++) {
                const QRgb base = srcRow[x / 2];

                const quint16 dnHi = hiRow[x];
                const quint16 dnLo = loRow[x / 2];

                if (dnHi == c.fill || dnLo == loFill) {
                    dstRow[x] = base;
                    continue;
                }

                const float lLo = dnLo * loScale + loOffset;
                if (lLo <= SharpenMinRadiance) {
                    // Night, or the dark edge of the terminator. Nothing to
                    // divide by, so the pixel keeps the 1 km value it had - the
                    // composite is simply doubled up there, which is what it
                    // already looked like.
                    dstRow[x] = base;
                    floored++;
                    continue;
                }

                const float lHi = dnHi * c.scale + c.offset;
                float k = lHi / lLo;
                if (k < SharpenMinRatio || k > SharpenMaxRatio) {
                    k = qBound(SharpenMinRatio, k, SharpenMaxRatio);
                    clamped++;
                }

                const float kDisplay = powf(k, invGamma);
                dstRow[x] = qRgb(qBound(0, qRound(qRed(base)   * kDisplay), 255),
                                 qBound(0, qRound(qGreen(base) * kDisplay), 255),
                                 qBound(0, qRound(qBlue(base)  * kDisplay), 255));
                sharpened++;
            }

            nSharpened.fetchAndAddRelaxed(sharpened);
            nFloored.fetchAndAddRelaxed(floored);
            nClamped.fetchAndAddRelaxed(clamped);
        });

        hiChunks++;
        emit progressCounter(30 + (68 * hiChunks) / 40);
    }

    if (hiChunks == 0) {
        qWarning() << "HRFI sharpen: no HRFI vis_06_hr chunks were read";
        return false;
    }

    const qint64 sharpened = nSharpened.loadRelaxed();
    const qint64 floored   = nFloored.loadRelaxed();
    const qint64 clamped   = nClamped.loadRelaxed();

    qDebug() << QString("HRFI sharpen: %1 of 40 FDHSI chunks, %2 of 40 HRFI, %3 ms")
                .arg(loChunks).arg(hiChunks).arg(timer.elapsed());
    qDebug() << QString("HRFI sharpen: %1 pixels sharpened, %2 below the noise floor, "
                        "%3 ratio clamped (%4 %)")
                .arg(sharpened).arg(floored).arg(clamped)
                .arg(sharpened > 0 ? 100.0 * clamped / sharpened : 0.0, 0, 'f', 3);

    emit progressCounter(100);
    return true;
}

void SegmentListGeostationary::ComposeGeoRGBRecipeMTG(int recipe, QString tex)
{
    this->tex = tex;
    //QtConcurrent::run(doComposeGeoRGBRecipe, this, recipe);
    this->ComposeGeoRGBRecipeMTGInThread(recipe);
}


void SegmentListGeostationary::ComposeGeoRGBRecipeMTGInThread(int recipe)
{
    geoindex = opts.currentgeotab;

    const RGBRecipe& rec = imageptrs->fci_rgbrecipes.at(recipe);

    // Collect unique bands needed by this recipe
    QStringList uniqueBands;
    QList<int> uniqueIdx;
    for (int ci = 0; ci < 3; ci++) {
        const RGBRecipeColor& col = rec.Colorvector.at(ci);
        for (int k = 0; k < col.channels.size(); k++) {
            if (!uniqueBands.contains(col.channels.at(k))) {
                uniqueBands.append(col.channels.at(k));
                uniqueIdx.append(col.spectral_channel_nbr.at(k));
            }
        }
    }
    // Bands a composite depends on without them being a colour of their own.
    for (int k = 0; k < rec.auxchannels.size() && k < rec.auxbands.size(); k++) {
        if (!uniqueBands.contains(rec.auxchannels.at(k))) {
            uniqueBands.append(rec.auxchannels.at(k));
            uniqueIdx.append(rec.auxbands.at(k));
        }
    }

    // Use IR resolution (5568) if any IR band is required, else VIS (11136)
    bool hasIR = false;
    for (int idx : uniqueIdx)
        if (idx >= 8) { hasIR = true; break; }

    // GeoColor keeps the full visible grid even though it needs two infrared
    // windows. Dropping to 5568 would halve the resolution of the daylit half -
    // the half people actually look at - to suit a night cloud layer that is
    // broad and soft and loses nothing by being doubled up instead.
    const int outRes = (rec.compose == RECIPE_GEOCOLOR) ? 11136
                                                        : (hasIR ? 5568 : 11136);
    const long totalPix = (long)outRes * outRes;

    int nBands = uniqueBands.size();
    QVector<float*> bandBuf(nBands, nullptr);
    for (int i = 0; i < nBands; i++) {
        bandBuf[i] = new float[totalPix];
        for (long p = 0; p < totalPix; p++) bandBuf[i][p] = FILL_VALUE_F;
    }

    progcounter = 0;
    emit progressCounter(5);

    // Julian date each output row was scanned, filled from the segments as they
    // are read. Negative means not yet known.
    QVector<double> rowJd(outRes, -1.0);

    QVector<float> bandScale(nBands, 1.0f);
    QVector<float> bandOffset(nBands, 0.0f);
    QVector<quint16> bandFill(nBands, 65535);
    QVector<float> bandSolarIrr(nBands, 1.0f);
    QVector<bool> bandMetaRead(nBands, false);

    // ---- pass 1: geometry and calibration, serial ---------------------------
    //
    // Every netCDF call in this function happens here, on one thread. netcdf-c
    // carries no locking of its own, so rather than hand the workers a file to
    // open, this pass reads what they need out of the headers and hands them a
    // task list. Header reads come off the network path even when the data is
    // copied locally; it is a few kilobytes per segment against the ~18 MB the
    // worker copies.
    QList<FCISegmentRead> segments;

    for (const QString& fname : segmentfilelist) {
        if (!fname.contains("BODY")) continue;

        QString network_path = this->getImagePath() + "/" + fname;

        const QDateTime segMid = fciSegmentMidTime(fname);
        const double segJd = segMid.isValid()
            ? segMid.toMSecsSinceEpoch() / 86400000.0 + 2440587.5
            : -1.0;

        QByteArray baFile = network_path.toUtf8();
        const char* pncfile = baFile.constData();

        int ncid;
        if (nc_open(pncfile, NC_NOWRITE, &ncid) != NC_NOERR) {
            qWarning() << "Cannot open:" << network_path;
            continue;
        }

        FCISegmentRead seg;
        seg.networkPath = network_path;
        seg.fileName    = QFileInfo(fname).fileName();

        for (int bi = 0; bi < nBands; bi++) {
            int bandIndex = uniqueIdx.at(bi);
            const QString& bandName = uniqueBands.at(bi);
            bool isIR = (bandIndex >= 8);
            int nativeRes = FCI_ROWS[bandIndex];

            QString strmeasured = "/data/" + bandName + "/measured";
            QByteArray baMeas = strmeasured.toLocal8Bit();
            int grp_measured;
            if (nc_inq_grp_full_ncid(ncid, baMeas.constData(), &grp_measured) != NC_NOERR) continue;

            int varid;
            if (nc_inq_varid(grp_measured, "effective_radiance", &varid) != NC_NOERR) continue;

            if (!bandMetaRead.at(bi)) {
                float sf = 1.0f, ao = 0.0f;
                quint16 fv = 65535;
                nc_get_att_float(grp_measured, varid, "scale_factor", &sf);
                nc_get_att_float(grp_measured, varid, "add_offset", &ao);
                nc_get_att_ushort(grp_measured, varid, "_FillValue", &fv);
                bandScale[bi] = sf;
                bandOffset[bi] = ao;
                bandFill[bi] = fv;
                if (!isIR) {
                    // channel_effective_solar_irradiance is a *variable* in the
                    // measured group, not an attribute on effective_radiance, and
                    // it is already in the radiance units (mW/(m2.(cm-1))). The
                    // old code looked for an attribute of another name, never
                    // found it, and always took the fallback below - which
                    // assumes DN 4095 means reflectance 1.0. It does not: FCI
                    // leaves headroom for bright cloud and glint, and 4095 is
                    // reflectance 1.389. Every solar band was 39 % too dark.
                    float si = 0.0f;
                    int sivid = -1;
                    if (nc_inq_varid(grp_measured, "channel_effective_solar_irradiance",
                                     &sivid) == NC_NOERR
                        && nc_get_var_float(grp_measured, sivid, &si) == NC_NOERR
                        && si > 0.0f && si < 1.0e30f) {
                        bandSolarIrr[bi] = si;
                    } else {
                        // Unit-independent fallback: solar_irr = 4095*sf*pi  →  reflectance = DN/4095
                        qWarning() << "FCI: no channel_effective_solar_irradiance for"
                                   << bandName << "- reflectance will be about 39 % low";
                        bandSolarIrr[bi] = 4095.0f * sf * (float)M_PI;
                    }
                    qDebug() << QString("FCI solar_irradiance for %1 = %2 (sf=%3)").arg(bandName).arg(bandSolarIrr[bi]).arg(sf);
                }
                bandMetaRead[bi] = true;
            }

            ushort start_row = 0, end_row = 0, start_col = 0, end_col = 0;
            int vid;
            if (nc_inq_varid(grp_measured, "start_position_row",    &vid) != NC_NOERR) continue;
            nc_get_var_ushort(grp_measured, vid, &start_row);
            if (nc_inq_varid(grp_measured, "end_position_row",      &vid) != NC_NOERR) continue;
            nc_get_var_ushort(grp_measured, vid, &end_row);
            if (nc_inq_varid(grp_measured, "start_position_column", &vid) != NC_NOERR) continue;
            nc_get_var_ushort(grp_measured, vid, &start_col);
            if (nc_inq_varid(grp_measured, "end_position_column",   &vid) != NC_NOERR) continue;
            nc_get_var_ushort(grp_measured, vid, &end_col);

            int nRows = (int)end_row - (int)start_row + 1;
            int nCols = (int)end_col - (int)start_col + 1;
            if (nRows <= 0 || nCols <= 0) continue;

            // Stamp these output rows with when the segment was scanned. Bands
            // of a segment share a time, so repeats are harmless.
            if (segJd > 0.0) {
                const int r0 = qBound(0, ((int)start_row - 1) * outRes / nativeRes, outRes - 1);
                const int r1 = qBound(0, ((int)end_row   - 1) * outRes / nativeRes, outRes - 1);
                for (int r = r0; r <= r1; ++r) rowJd[r] = segJd;
            }

            FCIBandRead br;
            br.dataset   = "/data/" + bandName + "/measured/effective_radiance";
            br.slot      = bi;
            br.bandIndex = bandIndex;
            br.startRow  = (int)start_row;
            br.startCol  = (int)start_col;
            br.nRows     = nRows;
            br.nCols     = nCols;
            br.nativeRes = nativeRes;
            br.scale     = bandScale.at(bi);
            br.offset    = bandOffset.at(bi);
            br.fill      = bandFill.at(bi);
            br.solarIrr  = bandSolarIrr.at(bi);
            seg.bands.append(br);
        }

        nc_close(ncid);

        if (!seg.bands.isEmpty())
            segments.append(seg);
    }

    // Where a band is subsampled 2:1, two segments land on the same output row
    // at every other boundary: chunk heights are odd - 278/279 rows visible,
    // 139/140 infrared - so a boundary at an odd absolute row halves onto the
    // row below it as well. The placement there is a read-modify-write, which
    // two threads must not share.
    //
    // Ownership goes by row position, not by the order the file list happens to
    // arrive in: the lower segment writes the shared row and the upper one puts
    // its version in a scratch row that is merged in afterwards, filling only
    // what the owner left empty. Deliberately not the order the serial loop
    // used - that took whichever segment the directory listing named first, and
    // on this data the last two segments of a disc arrive out of row order, so
    // one row in five thousand was resolved the opposite way from all the
    // others. Which pixel wins is worth a count or two of night-side noise;
    // being able to reproduce it is worth more.
    for (int bi = 0; bi < nBands; bi++) {
        if (FCI_ROWS[uniqueIdx.at(bi)] <= outRes)
            continue;                       // not subsampled, rows already disjoint

        QList<FCIBandRead*> parts;
        for (FCISegmentRead &seg : segments)
            for (FCIBandRead &b : seg.bands)
                if (b.slot == bi) parts.append(&b);

        std::sort(parts.begin(), parts.end(),
                  [](const FCIBandRead *a, const FCIBandRead *b) {
                      return a->startRow < b->startRow;
                  });

        int claimed = -1;                   // highest output row already owned
        for (FCIBandRead *b : parts) {
            const int firstOut = (b->startRow - 1) / 2;
            const int lastOut  = (b->startRow - 1 + b->nRows - 1) / 2;
            b->skipFirstRow = (firstOut <= claimed);
            claimed = qMax(claimed, lastOut);
        }
    }

    // One scratch row per deferring segment, held by index rather than by
    // pointer into the task list: the merge below runs after the task list has
    // been handed to blockingMap, and nothing here should depend on where its
    // elements happen to live.
    struct DeferredRow { int seg; int band; };
    QList<DeferredRow> deferred;
    for (int si = 0; si < segments.size(); si++)
        for (int bj = 0; bj < segments.at(si).bands.size(); bj++)
            if (segments.at(si).bands.at(bj).skipFirstRow)
                deferred.append({ si, bj });

    QVector<QVector<float>> deferredRows(deferred.size());
    for (int i = 0; i < deferred.size(); i++) {
        deferredRows[i].fill(FILL_VALUE_F, outRes);
        segments[deferred.at(i).seg].bands[deferred.at(i).band].sharedRow
                = deferredRows[i].data();
    }

    emit progressCounter(10);

    // ---- pass 2: read, decode and place, concurrently -----------------------
    const int segmentCount = segments.size();
    QAtomicInt segmentsDone(0);

    if (segmentCount > 0) {
        QtConcurrent::blockingMap(segments, [&](const FCISegmentRead &seg) {
            readFCISegment(seg, bandBuf, outRes);
            const int done = segmentsDone.fetchAndAddOrdered(1) + 1;
            emit progressCounter(10 + (60 * done) / segmentCount);
        });
    }

    // Merge the deferred boundary rows, now that nothing else is writing. Each
    // one fills only where its owner had no data - the limb, mostly, where the
    // row below the boundary is off the disc and the row above it is not.
    for (int i = 0; i < deferred.size(); i++) {
        const FCIBandRead& b = segments.at(deferred.at(i).seg)
                                       .bands.at(deferred.at(i).band);
        const long rowStart = (long)((b.startRow - 1) / 2) * outRes;
        float* dest = bandBuf.at(b.slot);
        const float* src = deferredRows.at(i).constData();
        for (int c = 0; c < outRes; c++) {
            if (dest[rowStart + c] == FILL_VALUE_F && src[c] != FILL_VALUE_F)
                dest[rowStart + c] = src[c];
        }
    }

    emit progressCounter(70);

    const bool geocolor = (rec.compose == RECIPE_GEOCOLOR);
    const bool veggreen = (rec.compose == RECIPE_VEGGREEN);

    // GeoColor is defined in terms of the corrected reflectances and of the
    // twilight fade that joins its two halves, so the correction is not
    // optional there the way it is for a plain RGB.
    if (geocolor && !opts.bFciRayleigh)
        qInfo() << "FCI GeoColor: applying the solar correction regardless of the"
                << "preference - the composite is defined on corrected"
                << "reflectances and the terminator blend comes from its"
                << "twilight fade";

    // Geometry recovered from the correction pass for the layered composite.
    // Defaults stand in if the correction bails out early: full day, all land,
    // which degrades to a plain daylit disc rather than to nonsense.
    QScopedArrayPointer<float>  fade;
    QScopedArrayPointer<quint8> water;
    if (geocolor) {
        fade.reset(new float[totalPix]);
        water.reset(new quint8[totalPix]);
        for (long p = 0; p < totalPix; p++) { fade[p] = 1.0f; water[p] = 0; }
    }

    // The vegetation enhancement wants the same land/sea mask, but it does not
    // force the correction the way GeoColor does, so it only gets one when the
    // preference has the correction running anyway. Without it the enhancement
    // falls back to the index alone, which reads open water as bare of
    // vegetation because it is - the near infrared drowns in it.
    if (veggreen && opts.bFciRayleigh) {
        water.reset(new quint8[totalPix]);
        for (long p = 0; p < totalPix; p++) water[p] = 0;
    }

    // Sun-normalise and remove Rayleigh path reflectance from the solar bands,
    // per band, before they are combined into R/G/B.
    if (opts.bFciRayleigh || geocolor)
        applyFCISolarCorrection(bandBuf, uniqueIdx, outRes, rowJd,
                                fade.data(), water.data());

    emit progressCounter(78);

    if (geocolor) {
        this->COFF = opts.geosatellites.at(geoindex).coffhrv;
        this->LOFF = opts.geosatellites.at(geoindex).loffhrv;
        this->CFAC = opts.geosatellites.at(geoindex).cfachrv;
        this->LFAC = opts.geosatellites.at(geoindex).lfachrv;

        imageptrs->InitializeImageGeostationary(outRes, outRes);
        composeFCIGeoColor(bandBuf, uniqueBands, outRes, rec,
                           fade.data(), water.data());

        for (int i = 0; i < nBands; i++) { delete[] bandBuf[i]; bandBuf[i] = nullptr; }

        maybeSharpenWithHRFI(rec);

        emit signalcomposefinished(kindofimage, geoindex);
        emit progressCounter(100);
        return;
    }

    // Combine bands into R/G/B result channels per recipe formula
    float* result[3];
    for (int ci = 0; ci < 3; ci++) {
        result[ci] = new float[totalPix];
        for (long p = 0; p < totalPix; p++) result[ci][p] = FILL_VALUE_F;
    }

    if (rec.compose == RECIPE_NORMDIFF) {
        // Smallest denominator an index is still allowed to have, in the same
        // reflectance units the bands are held in.
        //
        // A normalised difference is a ratio, and its noise is set by the
        // denominator alone: with a per-band noise of sigma, d(index) works out
        // at between sqrt(2) and 2 sigma / den whatever the split between the
        // bands. So the sum is exactly the right thing to gate on, and the only
        // question is where.
        //
        // FCI quantises to 3.39e-4 of reflectance per count - the same step in
        // vis_06 and vis_08, since the two scale factors are set against their
        // own solar irradiances. Zero radiance sits at count 204 with the night
        // noise a count or two either side of it, so on the unlit half both
        // bands hold nothing but that noise and the ratio of the two is
        // arbitrary: it lands on +1 or -1 and paints black-and-white speckle
        // over what should be an empty disc.
        //
        // Measured over three chunks of a real disc, day, night and terminator:
        // every pixel that saturated to +/-1 had a sum below 0.002, and the
        // darkest genuinely sunlit pixel anywhere had a sum of 0.03. The gap
        // between those two spans a factor of fifteen and nothing lives in it
        // but twilight. 0.01 sits in the middle - five times above the last
        // saturated pixel, three times below the first daylit one - and holds
        // the index noise there to 2 sigma / 0.01 = 0.07, under nine levels of
        // the 254 the index is drawn on.
        //
        // The solar correction, when it runs, already sets the night side to
        // exactly zero, so this changes nothing there. It ends the disc about a
        // degree and a half of solar zenith earlier in deep twilight, which is
        // well past sunset and no place to be reading a vegetation index.
        constexpr float MinIndexSignal = 0.01f;

        // Index recipes need the sum as well as the signed difference. Gather
        // both in one pass per colour so no second full-size buffer is needed -
        // at 11136 squared each one would cost half a gigabyte.
        for (int ci = 0; ci < 3; ci++) {
            const RGBRecipeColor& col = rec.Colorvector.at(ci);
            QVector<const float*> src;
            QVector<float> sign;
            for (int k = 0; k < col.channels.size(); k++) {
                src.append(bandBuf[uniqueBands.indexOf(col.channels.at(k))]);
                sign.append(col.subtract.at(k) ? -1.0f : 1.0f);
            }
            const int n = src.size();
            for (long p = 0; p < totalPix; p++) {
                float num = 0.0f, den = 0.0f;
                bool ok = true;
                for (int k = 0; k < n; k++) {
                    const float v = src.at(k)[p];
                    if (v == FILL_VALUE_F) { ok = false; break; }
                    num += sign.at(k) * v;
                    den += v;
                }
                // Too little light to divide by. Treat it as no data, exactly
                // like off the disc, which is what draws it black.
                result[ci][p] = (ok && den > MinIndexSignal) ? num / den
                                                             : FILL_VALUE_F;
            }
        }
    } else {
        for (int ci = 0; ci < 3; ci++) {
            const RGBRecipeColor& col = rec.Colorvector.at(ci);
            for (int k = 0; k < col.channels.size(); k++) {
                int bi = uniqueBands.indexOf(col.channels.at(k));
                bool subtract = col.subtract.at(k);
                const float* src = bandBuf[bi];
                for (long p = 0; p < totalPix; p++) {
                    if (src[p] == FILL_VALUE_F) {
                        result[ci][p] = FILL_VALUE_F;
                        continue;
                    }
                    if (result[ci][p] == FILL_VALUE_F)
                        result[ci][p] = subtract ? -src[p] : src[p];
                    else {
                        if (subtract) result[ci][p] -= src[p];
                        else          result[ci][p] += src[p];
                    }
                }
            }
        }
    }

    // Green the vegetation, on the linear reflectances and before the stretch.
    // Doing it here rather than on the finished pixels is the whole reason it is
    // a compose mode: past the gamma the numbers are brightnesses, not
    // reflectances, and neither the index nor the headroom would mean anything.
    if (veggreen) {
        const int iNir = uniqueBands.indexOf(rec.auxchannels.value(0));
        if (iNir < 0) {
            qWarning() << "FCI True Color NDVI: no"
                       << rec.auxchannels.value(0)
                       << "- vegetation enhancement is off, this is plain true colour";
        } else {
            const float *bNir = bandBuf.at(iNir);
            const quint8 *wmask = water.data();   // null unless the correction ran

            for (long p = 0; p < totalPix; p++) {
                if (result[0][p] == FILL_VALUE_F || result[1][p] == FILL_VALUE_F)
                    continue;
                if (wmask && wmask[p] != 0)
                    continue;

                const float nir = bNir[p];
                if (nir == FILL_VALUE_F)
                    continue;

                // Same guard the layered composite uses: below this there is not
                // enough light in either band for the ratio to mean anything.
                const float den = nir + result[0][p];
                if (den <= 1.0e-4f)
                    continue;

                const float veg = GeoColor::vegetationFraction(
                    (nir - result[0][p]) / den);
                if (veg <= 0.0f)
                    continue;

                const GeoColorRGB in  = { result[0][p], result[1][p], result[2][p] };
                const GeoColorRGB out = GeoColor::greenVegetation(in, nir, veg);
                result[1][p] = out.g;
            }
        }
    }

    for (int i = 0; i < nBands; i++) { delete[] bandBuf[i]; bandBuf[i] = nullptr; }

    emit progressCounter(80);

    // Set navigation parameters
    this->COFF = (outRes == 11136) ? opts.geosatellites.at(geoindex).coffhrv : opts.geosatellites.at(geoindex).coff;
    this->LOFF = (outRes == 11136) ? opts.geosatellites.at(geoindex).loffhrv : opts.geosatellites.at(geoindex).loff;
    this->CFAC = (outRes == 11136) ? opts.geosatellites.at(geoindex).cfachrv : opts.geosatellites.at(geoindex).cfac;
    this->LFAC = (outRes == 11136) ? opts.geosatellites.at(geoindex).lfachrv : opts.geosatellites.at(geoindex).lfac;

    imageptrs->InitializeImageGeostationary(outRes, outRes);

    for (int line = 0; line < outRes; line++) {
        QRgb* row_col = (QRgb*)imageptrs->ptrimageGeostationary->scanLine(outRes - 1 - line);
        for (int pixelx = 0; pixelx < outRes; pixelx++) {
            long i_pix = (long)line * outRes + pixelx;
            int r, g, b;
            if (result[0][i_pix] == FILL_VALUE_F ||
                result[1][i_pix] == FILL_VALUE_F ||
                result[2][i_pix] == FILL_VALUE_F) {
                r = g = b = 0;
            } else {
                // An index recipe stops one short of full scale, so 255 stays
                // available downstream to mean "no value here", and rounds
                // instead of truncating - the number carries meaning of its own,
                // it is not just how bright the pixel looks.
                const float outmax = (rec.compose == RECIPE_NORMDIFF) ? 254.0f : 255.0f;
                const float bias   = (rec.compose == RECIPE_NORMDIFF) ? 0.5f : 0.0f;

                int rgb[3];
                for (int ci = 0; ci < 3; ci++) {
                    const RGBRecipeColor& col = rec.Colorvector.at(ci);
                    float from = col.rangefrom;
                    float to   = col.rangeto;
                    float val  = result[ci][i_pix];
                    if (val < from) val = from;
                    if (val > to)   val = to;
                    float norm = (to != from) ? (val - from) / (to - from) : 0.0f;
                    float gv = outmax * powf(norm, 1.0f / col.gamma);
                    if (!col.inverse.isEmpty() && col.inverse.at(0)) gv = outmax - gv;
                    rgb[ci] = (int)qBound(0.0f, gv + bias, outmax);
                }
                r = rgb[0]; g = rgb[1]; b = rgb[2];
            }
            row_col[pixelx] = qRgb(r, g, b);
        }
    }

    for (int ci = 0; ci < 3; ci++) { delete[] result[ci]; result[ci] = nullptr; }

    maybeSharpenWithHRFI(rec);

    emit signalcomposefinished(kindofimage, geoindex);
    emit progressCounter(100);
}
