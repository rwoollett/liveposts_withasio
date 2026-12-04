#include "FetchPostById.h"

#include "apiserver/Session.h"
#include "apiserver/PQClient.h"
#include "apiserver/Response.h"
#include <redis_pubsub/publish/Publish.h>
#include <nlohmann/json.hpp>
#include <mtlog/mt_log.hpp>
#include "livepostsmodel/pq.h"

using json = nlohmann::json;
using Rest::RouteHandler;
using Timestamp::parseDate;

namespace Routes::LivePosts
{

  FetchPostByIdOp::FetchPostByIdOp(RequestContext ctx)
      : ctx_(std::move(ctx)), send_(std::move(ctx_.send))
  {
  }

  void FetchPostByIdOp::start()
  {
    if (!parseReq())
      return; // parseReq already sent error

    doWork();
  }

  bool FetchPostByIdOp::parseReq()
  {
    t0_ = std::chrono::system_clock::now();

    params_ = ctx_.session->getReqUrlParameters();

    if (params_["postId"].empty())
    {
      sendError("Invalid fetch post by id");
      return false;
    }

    // Build paramStrings_ (owned)
    paramStrings_.clear();
    paramStrings_.push_back(params_["postId"]);

    paramValues_.clear();
    paramValues_.push_back(paramStrings_[0].c_str()); // $1

    if (ctx_.role == "netproc")
    {
      mt_logging::logger().log({fmt::format(" FetchPostByIdOp::parseReq  Post {} Authorized role {}",
                                            params_["postId"],
                                            ctx_.role),
                                mt_logging::LogLevel::Debug, true});
      paramValues_.push_back(nullptr); // $2 = NULL
    }
    else
    {
      paramStrings_.push_back(ctx_.authUserId);
      paramValues_.push_back(paramStrings_[1].c_str()); // $2
    }

    // lengths + formats
    paramLengths_.assign(paramValues_.size(), 0);
    paramFormats_.assign(paramValues_.size(), 0);

    return true;
  }

  void FetchPostByIdOp::doWork()
  {
    auto self = shared_from_this();
    ctx_.db->asyncExecParams(
        sql,
        paramValues_,
        paramLengths_,
        paramFormats_,
        static_cast<int>(paramValues_.size()),
        [self](PGresult *res)
        { self->onWorkResult(res); });
  }

  void FetchPostByIdOp::onWorkResult(PGresult *res)
  {
    if (!res)
    {
      sendError("Fetch fetch post by id failed: " + ctx_.db->connErrorMessage());
      return;
    }

    auto status = PQresultStatus(res);

    // Fatal error
    if (status == PGRES_FATAL_ERROR)
    {
      std::string err = PQresultErrorMessage(res);
      PQclear(res);
      sendError("Fetch fetch post by id failed: " + err);
      return;
    }

    // Only PGRES_TUPLES_OK is the real INSERT ... RETURNING row
    if (status != PGRES_TUPLES_OK)
    {
      std::string err = PQresultErrorMessage(res);
      PQclear(res);
      sendError("Fetch fetch post by id failed: " + err);
      return;
    }

    // --- Success path: parse the returned rows ---
    try
    {
      json root;
      int cols = PQnfields(res);
      int rows = PQntuples(res);

      if (rows == 0)
      {
        root["fetchPostById"] = json::array();
        PQclear(res);
        sendSuccess(root.dump());
        return;
      }

      root["fetchPostById"] = json::array();
      for (int row = 0; row < rows; row++)
      {
        LivePostsModel::Post post = LivePostsModel::PG::Posts::fromPGRes(res, cols, row);
        root["fetchPostById"].push_back(post);
      }
      PQclear(res);
      auto t1 = std::chrono::system_clock::now();
      auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0_);
      mt_logging::logger().log({fmt::format(" FetchPostByIdOp::onWorkResult  duration :{} ms.  Post {}",
                                            milliseconds.count(),
                                            params_["postId"]),
                                mt_logging::LogLevel::Info, true});

      sendSuccess(root.dump());
    }
    catch (const std::exception &e)
    {
      PQclear(res);
      sendError(e.what());
    }
  }

  // --- Local helpers (no DbOpBase) ---
  void FetchPostByIdOp::sendError(const std::string &msg)
  {
    auto session = ctx_.session;
    auto &strand = session->strand();
    auto req = ctx_.req;
    net::dispatch(
        strand,
        [self = shared_from_this(),
         send = std::move(send_),
         req = std::move(req),
         body = std::move(msg)]() mutable
        {
          send(bad_request(req, body));
        });
  }

  void FetchPostByIdOp::sendSuccess(const std::string &body)
  {
    auto session = ctx_.session;
    auto &strand = session->strand();
    auto req = ctx_.req;
    net::dispatch(
        strand,
        [self = shared_from_this(),
         send = std::move(send_),
         req = std::move(req),
         body = std::move(body)]() mutable
        {
          send(success_request(req, body));
        });
  }
}