#ifndef OBJCHEADER_H
#define OBJCHEADER_H

#include <memory>
#include <string>
#include <QString>

class MacDirectoryAccess
{
  public:
    MacDirectoryAccess();
    ~MacDirectoryAccess();
    QString retainDirectory(const QString& directory);

  private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};

#define OBJ_C_SUCCESS_STRING "VidSimiliSuccess" // Arbitrary success string that must be checked by caller
#define OBJ_C_FAILURE_STRING "VidSimiliFailure" // Arbitrary failure string that must be checked by caller
// Distinct from a plain failure because it is worth telling the user how to fix it
#define OBJ_C_NO_PHOTOS_ACCESS_STRING "VidSimiliNoPhotosAccess"
// Photos only scripts the library it has open, so an original from any other library (a copy or backup on an external
// drive or NAS) or one already in Recently Deleted matches nothing. Adding that empty selection used to fail with
// AppleScript error 6, indistinguishable from real failures, so the caller gets this marker instead.
#define OBJ_C_NOT_IN_OPEN_LIBRARY_STRING "VidSimiliNotInOpenLibrary"

class Obj_C
{
  public:
    // from QT C++, convert char * with QString::fromLocal8Bit(char * stringHere)

    /* *
         * function:
         * return : string OBJ_C_SUCCESS_STRING if success, OBJ_C_NOT_IN_OPEN_LIBRARY_STRING if the library open in
         *          Photos holds no such media, or the error if error
        * */
    static char*
    obj_C_addMediaToAlbum(char* albumName,
                          char* mediaId); //We define a static method to call the function directly using the class_name

    // Photos stores library videos under opaque IDs, so the on-disk filename is
    // useless to the user. We used to ask Photos for the real name with
    // NSAppleScript / osascript, which was slow on every comparison. PhotoKit
    // looks up one PHAsset by local identifier in a few milliseconds, and we
    // already declare Photos library access for adding media to albums.
    // The owning std::string is safe to pass back across the Objective-C++ boundary.
    static std::string obj_C_getMediaNameFromPhotoKit(const std::string& mediaId);

    /* *
         * function:
         * return :  string OBJ_C_SUCCESS_STRING if success, or the error if error
        * */
    static char* obj_C_revealMediaInPhotosApp(char* mediaId);
};

#endif // OBJCHEADER_H
