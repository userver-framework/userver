# gRPC server middleware implementation

## Two main classes

There are two main interfaces for implementing a middleware:
1. @ref ugrpc::server::MiddlewareBase. Class that implements the main logic of a middleware
2. @ref ugrpc::server::SimpleMiddlewareFactoryComponent short-cut for simple cases without static options.
    * Or @ref ugrpc::server::MiddlewareFactoryComponentBase to declare static options.

## MiddlewareBase

@anchor grpc_server_hooks
### PreCallStart and PostCallFinish

@ref ugrpc::server::MiddlewareBase::PreCallStart runs in pipeline order before the handler task is scheduled.
It runs outside a coroutine.
Hooks must be fast and non-blocking and must not use coroutine-only APIs.
Calling @ref ugrpc::server::MiddlewareCallContext::SetError or throwing an exception stops acceptance:
the remaining hooks do not run and no handler task is started.

@ref ugrpc::server::MiddlewareBase::PostCallFinish runs once, in reverse order, for each middleware whose
`PreCallStart` returned successfully without setting an error. `PostCallFinish` receives the final status, or
`std::nullopt` if processing ended without a final status. The status does not guarantee delivery to the client;
the hook does not wait for gRPC's transport completion event.

`PostCallFinish` may run outside a coroutine and must be fast and non-blocking.

All server middleware hooks receive @ref ugrpc::server::MiddlewareCallContext.
In `PreCallStart` and `PostCallFinish`, use @ref ugrpc::server::MiddlewareCallContext::GetOptionalSpan to
access the call span. It returns an empty @ref utils::OptionalRef if the span has not been created.
@ref ugrpc::server::MiddlewareCallContext::GetSpan requires an initialized span.

@dot
digraph Pipeline {
  node [shape=box];
  compound=true;
  fixedsize=true;
  rankdir=LR;
  tooltip = "You didn't hit the arrow with the cursor :-)";
  labeljust = "l";
  labelloc = "t";

  subgraph cluster_FirstMiddleware {
    shape=box;
    label = "FirstMiddleware";
    rankdir=TB;

    FirstMiddlewarePreCallStart [label = "PreCallStart"];
    FirstMiddlewarePostCallFinish [label = "PostCallFinish"];
  }

  subgraph cluster_SecondMiddleware{
    shape=box;
    label = "SecondMiddleware";
    rankdir=TB;

    SecondMiddlewarePreCallStart [label = "PreCallStart"];
    SecondMiddlewarePostCallFinish [label = "PostCallFinish"];
  }

  subgraph cluster_RpcHandling {
    shape=box;
    label = "RPC handling";
    rankdir=TB;

    {
      rank=same;
      StartCall [label = "Start call"];
      FinishCall [label = "Finish call"];
    }

    {
      rank=same;
      ReceiveMessages [label = "Receive messages", shape=box];
      HandleRPC [label = "Handle RPC (user gRPC-service code)", shape=box];
      SendMessages [label = "Send messages", shape=box];
    }
  }
  ReceiveMessages -> HandleRPC -> SendMessages

  FirstMiddlewarePreCallStart -> SecondMiddlewarePreCallStart;
  SecondMiddlewarePreCallStart -> StartCall;
  StartCall -> ReceiveMessages;
  SendMessages -> FinishCall;
  FinishCall -> SecondMiddlewarePostCallFinish;
  SecondMiddlewarePostCallFinish -> FirstMiddlewarePostCallFinish;

  // fake edges and `invis` style is needed for a good appearance
  SendMessages -> HandleRPC [style=invis];
  HandleRPC -> ReceiveMessages [style=invis];

  Pipeline[label = "PreCallStart/PostCallFinish middleware hooks order", shape=plaintext, rank="main"];
}
@enddot

### OnCallStart and OnCallFinish

Methods @ref ugrpc::server::MiddlewareBase::OnCallStart and @ref ugrpc::server::MiddlewareBase::OnCallFinish are called once per grpc Call (RPC).

`OnCallStart` is called after `PreCallStart` - when the handler task is started and the initial request (if any) is
deserialized.
`OnCallFinish` is called before `PostCallFinish` - when the last message is sent or before the error status is sent to a client.

`OnCallStart` hooks are called in the order of middlewares. `OnCallFinish` hooks are called in the reverse order of middlewares

@dot
digraph Pipeline {
  node [shape=box];
  compound=true;
  fixedsize=true;
  rankdir=LR;
  tooltip = "You didn't hit the arrow with the cursor :-)";
  labeljust = "l";
  labelloc = "t";

  subgraph cluster_FirstMiddleware {
    shape=box;
    label = "FirstMiddleware";
    rankdir=TB;

    FirstMiddlewareOnCallStart [label = "OnCallStart"];
    FirstMiddlewareOnCallFinish [label = "OnCallFinish" ];
  }

  subgraph cluster_SecondMiddleware{
    shape=box;
    label = "SecondMiddleware";
    rankdir=TB;

    SecondMiddlewareOnCallStart [label = "OnCallStart"];
    SecondMiddlewareOnCallFinish [label = "OnCallFinish"];
  }

  subgraph cluster_RpcHandling {
    shape=box;
    label = "RPC handling";
    rankdir=TB;

    HandleRPC [label = "Handle RPC", shape=box];
  }

  subgraph cluster_RpcHandling {
    shape=box;
    rankdir=TB;

    {
      rank=same;
      ReceiveMessages [label = "Receive messages", shape=box];
      HandleRPC [label = "Handle RPC (user gRPC-service code)", shape=box];
      SendMessages [label = "Send messages", shape=box];
    }
  }
  ReceiveMessages -> HandleRPC -> SendMessages

  FirstMiddlewareOnCallStart -> SecondMiddlewareOnCallStart;
  SecondMiddlewareOnCallStart -> ReceiveMessages;
  SendMessages -> SecondMiddlewareOnCallFinish;
  SecondMiddlewareOnCallFinish -> FirstMiddlewareOnCallFinish;

  // fake edges and `invis` is need for a good appearance
  SendMessages -> HandleRPC [style=invis];
  HandleRPC -> ReceiveMessages [style=invis];

  Pipeline[label = "OnCallStart/OnCallFinish middleware hooks order", shape=plaintext, rank="main"];
}
@enddot

#### Per-Call (RPC) hooks implementation example

@snippet samples/grpc_middleware_service/src/middlewares/server/auth.hpp Middleware declaration
@snippet samples/grpc_middleware_service/src/middlewares/server/auth.cpp Middleware implementation

Register the component.

@snippet samples/grpc_middleware_service/main.cpp gRPC middleware sample - components registration

The static YAML config.

@snippet samples/grpc_middleware_service/configs/static_config.yaml grpc-server-auth static config

### PostRecvMessage and PreSendMessage

You can add some behavior on each request/response. Especially, it can be important for grpc-stream. See about streams in @ref scripts/docs/en/userver/grpc/grpc.md.

`PostRecvMessage` hooks are called in the direct middlewares order. `PreSendMessage` hooks are called in the reversed order.

@dot
digraph Pipeline {
  node [shape=box];
  compound=true;
  fixedsize=true;
  rankdir=LR;
  tooltip = "You didn't hit the arrow with the cursor :-)";
  labeljust = "l";
  labelloc = "t";

  subgraph cluster_NetworkInteraction {
    shape=box;
    label = "Network interaction";

    ReadMessageFromNetwork [label = "Read a message from network", shape=box];
    WriteMessageToNetwork [label = "Write a message to network", shape=box];
  }

  subgraph cluster_FirstMiddleware {
    shape=box;
    label = "FirstMiddleware";

    FirstMiddlewarePostRecvMessage [label = "PostRecvMessage", shape=box];
    FirstMiddlewarePreSendMessage [label = "PreSendMessage", shape=box];
  }

  subgraph cluster_SecondMiddleware{
    shape=box;
    label = "SecondMiddleware";

    SecondMiddlewarePostRecvMessage [label = "PostRecvMessage", shape=box];
    SecondMiddlewarePreSendMessage [label = "PreSendMessage", shape=box];
  }

  subgraph cluster_UserServiceCode {
    shape=box;
    label = "User gRPC-service code";

    AcceptMessage [label = "Read a request message", shape=box];
    ReturnMessage [label = "Write a response message", shape=box];
  }

  ReadMessageFromNetwork -> FirstMiddlewarePostRecvMessage -> SecondMiddlewarePostRecvMessage -> AcceptMessage
  ReturnMessage -> SecondMiddlewarePreSendMessage -> FirstMiddlewarePreSendMessage -> WriteMessageToNetwork

  Pipeline[label = "PostRecvMessage/PreSendMessage middleware hooks order", shape=plaintext, rank="main"];
}
@enddot

For more information about the middlewares order:
@see @ref scripts/docs/en/userver/grpc/middlewares_order.md.

#### Per-message hooks implementation example

@snippet grpc/functional_tests/middleware_server/src/my_middleware.hpp gRPC CallRequestHook declaration example
@snippet grpc/functional_tests/middleware_server/src/my_middleware.cpp gRPC CallRequestHook impl example

The static YAML config.

@snippet grpc/functional_tests/middleware_server/static_config.yaml my-middleware-server config

Register the middleware component in the component system.

@snippet grpc/functional_tests/middleware_server/src/main.cpp Register middlewares


## MiddlewareFactoryComponent

We use a simple short-cut @ref ugrpc::server::SimpleMiddlewareFactoryComponent in the example above.
To declare static config options of your middleware see @ref scripts/docs/en/userver/grpc/middlewares_configuration.md.

## Exceptions and errors in middlewares

To fully understand what happens when middleware hooks fail, you should understand the middlewares order:
@see @ref grpc_server_middlewares_order.

If you want to interrupt a Call (RPC) in middlewares, use @ref ugrpc::server::MiddlewareCallContext::SetError.

If you throw an exception in middleware hooks, that exception will be translated to `grpc::Status` (by default `grpc::StatusCode::UNKNOWN`) and next hooks won't be called.
@ref server::handlers::CustomHandlerException is translated to a relevant `grpc::Status`.

Errors from @ref ugrpc::server::MiddlewareBase::OnCallStart,
@ref ugrpc::server::MiddlewareBase::PostRecvMessage,
@ref ugrpc::server::MiddlewareBase::PreSendMessage and
@ref ugrpc::server::MiddlewareBase::PreSendStatus are handled like exceptions or error statuses from the user handler:

* the final error status is logged by @ref ugrpc::server::middlewares::log::Component during
  @ref ugrpc::server::MiddlewareBase::OnCallFinish, if that middleware's completion hook is reached and logging is enabled;
* when the RPC finishes with an error status, its summary is additionally attached to the span in the `error_msg` tag.

Errors from @ref ugrpc::server::MiddlewareBase::PreCallStart do not reach the regular logging middleware.
@ref ugrpc::server::MiddlewareCallContext::SetError does not automatically produce a log message;
exceptions may produce a separate diagnostic log.

Exceptions from @ref ugrpc::server::MiddlewareBase::OnCallFinish and @ref ugrpc::server::MiddlewareBase::PostCallFinish
are logged separately. They do not change the final status.
@ref ugrpc::server::MiddlewareCallContext::SetError in these hooks does not change the final status
or automatically produce a log message.

@note But exceptions are not the best practice in middleware hooks ⇒ prefer `SetError`.

### Errors and OnCallFinish/PostCallFinish

@ref ugrpc::server::MiddlewareBase::OnCallFinish is called for all middlewares whose
@ref ugrpc::server::MiddlewareBase::OnCallStart hook completed successfully without setting an error.
Exceptions thrown from this completion hook are logged and do not prevent the remaining completion hooks from running.

@ref ugrpc::server::MiddlewareBase::PostCallFinish is called for all middlewares whose
@ref ugrpc::server::MiddlewareBase::PreCallStart hook completed successfully without setting an error.
Exceptions thrown from this completion hook are logged and do not prevent the remaining completion hooks from running.

Calling @ref ugrpc::server::MiddlewareCallContext::SetError or throwing an exception in
@ref ugrpc::server::MiddlewareBase::OnCallFinish or @ref ugrpc::server::MiddlewareBase::PostCallFinish cannot change
the final status passed to these hooks.

### The call path example with errors in the pipeline

There are 3 middlewares `A`, `B`, `C`.
Cases:
1. `A::PreCallStart` and `B::PreCallStart` succeed, but `C::PreCallStart` fails (by `SetError` or exception) ⇒ `B::PostCallFinish` and `A::PostCallFinish` will be called (remember that `PostCallFinish` order is reversed).
2. All `PreCallStart` succeed, `A::OnCallStart` and `B::OnCallStart` succeed, but `C::OnCallStart` fails (by `SetError` or exception) ⇒ `B::OnCallFinish` and `A::OnCallFinish` will be called (remember that `OnCallFinish` order is reversed), then `PostCallFinish` will be called for all middlewares in the reverse order (`C`, `B`, `A`).
3. If all `PreCallStart` and `OnCallStart` succeed and `C::OnCallFinish` fails, `B::OnCallFinish` and `A::OnCallFinish` will be called, then `PostCallFinish` will be called for all middlewares in the reverse order (`C`, `B`, `A`).
4. If all `PreCallStart`, `OnCallStart` and `OnCallFinish` succeed and `C::PostCallFinish` fails, `B::PostCallFinish` and `A::PostCallFinish` still will be called.
5. If a handler returns an error, all `OnCallFinish` and `PostCallFinish` will be called.
6. If an error in `PostRecvMessage` or `PreSendMessage` ends the RPC, `OnCallFinish` runs only for middleware whose
   `OnCallStart` succeeded. For example, if all `PreCallStart` hooks succeed and `B::PostRecvMessage` fails on the
   initial unary request, `B::OnCallFinish` and `A::OnCallFinish` run in that order. `PostCallFinish` then runs for
   `C`, `B`, and `A`.

## Using static config options in middlewares

There are two ways to implement a middleware component. You can see above @ref ugrpc::server::SimpleMiddlewareFactoryComponent. This component is needed
for simple cases without static config options of a middleware.

@note In that case, `kName` and `kDependency` (@ref middlewares::MiddlewareDependencyBuilder) must be in a middleware class (as shown above).

If you want to use static config options for your middleware, use @ref ugrpc::server::MiddlewareFactoryComponentBase.
@see @ref scripts/docs/en/userver/grpc/middlewares_configuration.md.

To override static config options of a middleware per a server see @ref grpc_middlewares_config_override.


@anchor grpc_server_middlewares_order
## Middleware order

Before starting to read specifics of server middlewares ordering:
@see @ref scripts/docs/en/userver/grpc/middlewares_order.md.

There are simple cases above: we just set `Auth` group for one middleware and use a default constructor of `MiddlewareDependencyBuilder` in other middleware.
Here we say that all server middlewares are located in these groups.

`PreCore` group is called firstly, then `Logging` and so forth...

@dot
digraph Pipeline {
  compound=true;
  fixedsize=true;
  rankdir=TB;
  labelloc="t";
  label="grpc-server-middlewares-pipeline\nfrom the start to the end";
  center=true;
  shape=box;
  node [shape=box];

  subgraph cluster_PreCore {
    label="";
    node [shape=box, width=2.0];

    node_PreCore [label="PreCore", penwidth=0, height=0, width=1];
    GracefulShutdownHeaders [label="grpc-server-graceful-shutdown-headers"];

    node_PreCore -> GracefulShutdownHeaders [style=invis, minlen=0];
  }

  subgraph cluster_Logging {
    label="";
    node [shape=box, width=2.0];

    node_Logging [label="Logging", penwidth=0, height=0, width=1];
    AccessLog [label="grpc-server-access-log"];
    Logging [label="grpc-server-logging"];

    node_Logging -> AccessLog [style=invis, minlen=0];
    AccessLog -> Logging [minlen=2];

    {rank=same node_Logging AccessLog Logging}
  }

  subgraph cluster_Auth {
    label="";
    node [shape=box, width=2.0];

    node_Auth [label="Auth", penwidth=0, height=0, width=1];
  }

  subgraph cluster_Core {
    label="";
    node [shape=box, width=2.0];

    node_Core [label="Core", penwidth=0, height=0, width=1];
    CongestionControl [label="grpc-server-congestion-control"];
    DeadlinePropagation [label="grpc-server-deadline-propagation"];

    node_Core -> CongestionControl [style=invis, minlen=0];
    CongestionControl -> DeadlinePropagation [minlen=2];

    {rank=same node_Core CongestionControl DeadlinePropagation}
  }

  subgraph cluster_PostCore {
    label="";
    node [shape=box, width=2.0];

    node_PostCore [label="PostCore", penwidth=0, height=0, width=1];
  }

  subgraph cluster_User {
    label="";
    node [shape=box, width=2.0];

    node_User [label="User", penwidth=0, height=0, width=1];
    Baggage [label="grpc-server-baggage"];
    HeadersPropagator [label="grpc-server-headers-propagator"];

    node_User -> Baggage [style=invis, minlen=0];
    node_User -> HeadersPropagator [style=invis, minlen=0];

    {rank=same node_User Baggage HeadersPropagator}
  }

  node_PreCore -> node_Logging [ltail=cluster_PreCore, lhead=cluster_Logging];
  node_Logging -> node_Auth [ltail=cluster_Logging, lhead=cluster_Auth];
  node_Auth -> node_Core [ltail=cluster_Auth, lhead=cluster_Core];
  node_Core -> node_PostCore [ltail=cluster_Core, lhead=cluster_PostCore];
  node_PostCore -> node_User [ltail=cluster_PostCore, lhead=cluster_User];
}
@enddot


@htmlonly <div class="bottom-nav"> @endhtmlonly
⇦ @ref scripts/docs/en/userver/grpc/server_middlewares.md | @ref scripts/docs/en/userver/grpc/client_middlewares.md ⇨
@htmlonly </div> @endhtmlonly
