#include "xtream/VodInfoCommon.h"

#include <rapidjson/document.h>

#include <string>

namespace xtream {

namespace {

std::string GetStr(const rapidjson::Value &v, const char *key) {
  if (!v.IsObject() || !v.HasMember(key))
    return std::string();
  const auto &f = v[key];
  if (f.IsString())
    return f.GetString();
  return std::string();
}

double GetDouble(const rapidjson::Value &v, const char *key) {
  if (!v.IsObject() || !v.HasMember(key))
    return 0.0;
  const auto &f = v[key];
  if (f.IsDouble())
    return f.GetDouble();
  if (f.IsInt())
    return static_cast<double>(f.GetInt());
  if (f.IsString()) {
    try {
      return std::stod(f.GetString());
    } catch (...) {
      return 0.0;
    }
  }
  return 0.0;
}

std::string ReadYear(const rapidjson::Value &v) {
  std::string y = GetStr(v, "year");
  if (!y.empty())
    return y;
  const std::string rd = GetStr(v, "releasedate");
  if (rd.size() >= 4)
    return rd.substr(0, 4);
  return std::string();
}
} // namespace

InfoFields ParseInfoJson(const std::string &json) {
  InfoFields fields;
  if (json.empty())
    return fields;

  rapidjson::Document d;
  if (d.Parse(json.c_str()).HasParseError() || !d.IsObject())
    return fields;

  const rapidjson::Value *info = &d;
  if (d.HasMember("info") && d["info"].IsObject())
    info = &d["info"];

  fields.plot = GetStr(*info, "plot");
  if (fields.plot.empty())
    fields.plot = GetStr(*info, "description");
  fields.cast = GetStr(*info, "cast");
  if (fields.cast.empty())
    fields.cast = GetStr(*info, "actors");
  fields.director = GetStr(*info, "director");
  fields.genre = GetStr(*info, "genre");
  if (fields.genre.empty())
    fields.genre = GetStr(*info, "genres");
  fields.duration = GetStr(*info, "duration");
  fields.episodeRunTime = GetStr(*info, "episode_run_time");
  if (fields.episodeRunTime.empty())
    fields.episodeRunTime = fields.duration;
  fields.youtubeTrailer = GetStr(*info, "youtube_trailer");
  if (fields.youtubeTrailer.empty())
    fields.youtubeTrailer = GetStr(*info, "trailer");
  fields.rating = GetDouble(*info, "rating");
  fields.year = ReadYear(*info);

  return fields;
}

std::string ExtractYearFromInfoJson(const std::string &json) {
  if (json.empty())
    return std::string();

  rapidjson::Document d;
  if (d.Parse(json.c_str()).HasParseError() || !d.IsObject())
    return std::string();

  const rapidjson::Value *info = &d;
  if (d.HasMember("info") && d["info"].IsObject())
    info = &d["info"];

  return ReadYear(*info);
}

wxString NormalizeTrailerUrl(const std::string &idOrUrl) {
  if (idOrUrl.empty())
    return wxString();
  if (idOrUrl.find("://") != std::string::npos)
    return wxString::FromUTF8(idOrUrl);
  return wxString::FromUTF8(
      std::string("https://www.youtube.com/watch?v=") + idOrUrl);
}

} // namespace xtream
